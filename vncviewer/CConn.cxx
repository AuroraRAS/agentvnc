/* Copyright (C) 2002-2005 RealVNC Ltd.  All Rights Reserved.
 * Copyright (C) 2011 D. R. Commander.  All Rights Reserved.
 * Copyright 2009-2014 Pierre Ossman for Cendio AB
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

#include <assert.h>
#include <stdlib.h>
#include <chrono>
#ifndef _WIN32
#include <unistd.h>
#endif

#ifdef HAVE_GNUTLS
#include <gnutls/x509.h>
#endif

#include <core/Configuration.h>
#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/Timer.h>
#include <core/i18n.h>
#include <core/string.h>
#include <core/time.h>
#include <core/xdgdirs.h>

#include <rdr/FdInStream.h>
#include <rdr/FdOutStream.h>
#include <rdr/TLSException.h>

#include <rfb/CMsgWriter.h>
#include <rfb/CSecurity.h>
#include <rfb/Exception.h>
#include <rfb/PixelBuffer.h>
#include <rfb/Security.h>
#include <rfb/fenceTypes.h>
#include <rfb/obfuscate.h>
#include <rfb/screenTypes.h>

#include <network/TcpSocket.h>
#ifndef WIN32
#include <network/UnixSocket.h>
#endif

#include <FL/Fl.H>
#include <algorithm>
#include <map>
#ifndef WIN32
#include <poll.h>
#endif

#include <FL/fl_ask.H>

#ifndef XK_VoidSymbol
#define XK_LATIN1
#define XK_MISCELLANY
#include <rfb/keysymdef.h>
#endif

#include <rdr/BufferedOutStream.h>
#include <rfb/fileTransferTypes.h>

#include "fltk/layout.h"
#include "fltk/util.h"
#include "AudioOutput.h"
#include "AuthDialog.h"
#include "CConn.h"
#include "ChatDialog.h"
#ifndef WIN32
#include "FtpServer.h"
#endif
#include "GIIInput.h"
#include "OptionsDialog.h"
#include "DesktopWindow.h"
#include "PlatformPixelBuffer.h"
#include "keysym2ucs.h"
#include "parameters.h"
#include "vncviewer.h"

#ifndef WIN32
namespace {

class ViewerFtpEventLoop : public FtpEventLoop {
public:
  void setFdWatch(int fd, bool read, bool write,
                  FdCallback cb, void* data) override
  {
    if (!::headless)
      Fl::remove_fd(fd, FL_READ | FL_WRITE | FL_EXCEPT);

    if (!read && !write) {
      watches_.erase(fd);
      return;
    }

    WatchEntry& e = watches_[fd];
    e.read = read;
    e.write = write;
    e.cb = cb;
    e.data = data;

    if (!::headless) {
      int when = (read ? FL_READ : 0) | (write ? FL_WRITE : 0);
      Fl::add_fd(fd, when, &ViewerFtpEventLoop::fdTrampoline, this);
    }
  }

  void removeFd(int fd) override
  {
    if (!::headless)
      Fl::remove_fd(fd, FL_READ | FL_WRITE | FL_EXCEPT);
    watches_.erase(fd);
  }

  void addTimer(int delayMs, TimerCallback cb, void* data) override
  {
    if (!::headless) {
      Fl::add_timeout(delayMs / 1000.0, cb, data);
      return;
    }
    removeTimer(cb, data);
    TimerEntry te;
    te.due = std::chrono::steady_clock::now() +
             std::chrono::milliseconds(delayMs);
    te.cb = cb;
    te.data = data;
    timers_.push_back(te);
  }

  void removeTimer(TimerCallback cb, void* data) override
  {
    if (!::headless) {
      Fl::remove_timeout(cb, data);
      return;
    }
    for (size_t i = 0; i < timers_.size(); ) {
      if (timers_[i].cb == cb && timers_[i].data == data)
        timers_.erase(timers_.begin() + i);
      else
        i++;
    }
  }

  void collectPollFds(std::vector<struct pollfd>* outFds,
                      int* nextTimeoutMs) const
  {
    if (outFds != nullptr) {
      for (std::map<int, WatchEntry>::const_iterator it = watches_.begin();
           it != watches_.end(); ++it) {
        short ev = 0;
        if (it->second.read)
          ev |= POLLIN;
        if (it->second.write)
          ev |= POLLOUT;
        if (ev != 0) {
          struct pollfd pfd;
          pfd.fd = it->first;
          pfd.events = ev;
          pfd.revents = 0;
          outFds->push_back(pfd);
        }
      }
    }

    if (nextTimeoutMs != nullptr && !timers_.empty()) {
      std::chrono::steady_clock::time_point now =
        std::chrono::steady_clock::now();
      for (size_t i = 0; i < timers_.size(); i++) {
        int64_t rem = std::chrono::duration_cast<std::chrono::milliseconds>(
          timers_[i].due - now).count();
        if (rem < 0)
          rem = 0;
        if (*nextTimeoutMs < 0 || rem < *nextTimeoutMs)
          *nextTimeoutMs = static_cast<int>(rem);
      }
    }
  }

  void handlePollEvents(const std::vector<struct pollfd>& pfds,
                        size_t startIdx)
  {
    for (size_t i = startIdx; i < pfds.size(); i++) {
      short rev = pfds[i].revents;
      if (rev == 0)
        continue;
      int fd = pfds[i].fd;
      std::map<int, WatchEntry>::iterator it = watches_.find(fd);
      if (it == watches_.end())
        continue;
      WatchEntry entry = it->second;
      if (entry.cb != nullptr) {
        bool readable = entry.read &&
                        ((rev & (POLLIN | POLLHUP | POLLERR)) != 0);
        bool writable = entry.write &&
                        ((rev & (POLLOUT | POLLHUP | POLLERR)) != 0);
        entry.cb(fd, readable, writable, entry.data);
      }
    }

    if (!timers_.empty()) {
      std::chrono::steady_clock::time_point now =
        std::chrono::steady_clock::now();
      std::vector<TimerEntry> due;
      for (size_t i = 0; i < timers_.size(); ) {
        if (timers_[i].due <= now) {
          due.push_back(timers_[i]);
          timers_.erase(timers_.begin() + i);
        } else {
          i++;
        }
      }
      for (size_t i = 0; i < due.size(); i++) {
        if (due[i].cb != nullptr)
          due[i].cb(due[i].data);
      }
    }
  }

private:
  struct WatchEntry {
    bool read;
    bool write;
    FdCallback cb;
    void* data;
  };

  struct TimerEntry {
    std::chrono::steady_clock::time_point due;
    TimerCallback cb;
    void* data;
  };

  static void fdTrampoline(FL_SOCKET fd, void* data)
  {
    ViewerFtpEventLoop* self = static_cast<ViewerFtpEventLoop*>(data);
    int ifd = static_cast<int>(fd);
    std::map<int, WatchEntry>::iterator it = self->watches_.find(ifd);
    if (it == self->watches_.end())
      return;
    WatchEntry entry = it->second;
    if (entry.cb != nullptr)
      entry.cb(ifd, entry.read, entry.write, entry.data);
  }

  std::map<int, WatchEntry> watches_;
  std::vector<TimerEntry> timers_;
};

class CConnFtpBackend : public FtpBackend {
public:
  explicit CConnFtpBackend(CConn* cc) : cc_(cc) {}

  bool isViewOnly() const override { return ::viewOnly; }
  bool isConnected() const override
  {
    return cc_->state() == rfb::CConnection::RFBSTATE_NORMAL;
  }
  rfb::FileTransferClient* fileTransfer() override
  {
    return &cc_->fileTransferClient();
  }
  void flushOutput() override { cc_->flushOutput(); }
  bool isOutputCongested() const override { return cc_->isOutputCongested(); }

private:
  CConn* cc_;
};

}
#endif

std::string CConn::savedUsername;
std::string CConn::savedPassword;

static core::LogWriter vlog("CConn");

// 8 colours (1 bit per component)
static const rfb::PixelFormat verylowColourPF(8, 3,false, true,
                                              1, 1, 1, 2, 1, 0);
// 64 colours (2 bits per component)
static const rfb::PixelFormat lowColourPF(8, 6, false, true,
                                          3, 3, 3, 4, 2, 0);
// 256 colours (2-3 bits per component)
static const rfb::PixelFormat mediumColourPF(8, 8, false, true,
                                             7, 7, 3, 5, 2, 0);

// Time new bandwidth estimates are weighted against (in ms)
static const unsigned bpsEstimateWindow = 1000;

static int64_t steadyNowMs()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(
    steady_clock::now().time_since_epoch()).count();
}

struct ScopedBool {
  bool& flag;
  explicit ScopedBool(bool& f) : flag(f) { flag = true; }
  ~ScopedBool() { flag = false; }
};

CConn::CConn()
  : serverPort(0), sock(nullptr),
    msgTimer(this, &CConn::processNextMsg), desktop(nullptr),
    audioOutput(nullptr),
#ifndef WIN32
    ftpLoop(nullptr), ftpBackend(nullptr), ftpServer(nullptr),
#endif
    updateCount(0), pixelCount(0),
    lastServerEncoding((unsigned int)-1), bpsEstimate(20000000),
    agentBridge(nullptr), sessionInitialized(false),
    socketWatched(false), socketWatchWrite(false),
    agentPaused(false), authPromptActive(false), inFramebufferUpdate(false),
    frameSeq(0), damageCount(0), resizeCount(0), lastUpdateMs(0),
    nextAgentKeyCode(0x40000000),
    hasAgentClipboard(false), hasRemoteClipboardData(false),
    legacyRemoteClipboard(false), remoteClipboardSequence(0),
    humanActionCount(0), lastHumanInputMs(0), lastAgentButtonMask(0)
{
  setShared(::shared);

  supportsLocalCursor = true;
  supportsCursorPosition = true;
  supportsDesktopResize = true;
  supportsLEDState = true;
  chatReadOnly = ::viewOnly;
  if (chatProtocol == "Auto")
    chatMode = ChatMode::Auto;
  else if (chatProtocol == "Ultra")
    chatMode = ChatMode::Ultra;
  else if (chatProtocol == "RealVNC")
    chatMode = ChatMode::RealVNC;
#ifndef WIN32
  supportsFileTransfer = true;
  preferTightForFileTransfer = ::ftpServer;
  fileTransferClient().setAutoDetectRealVNC(::ftpServer);
#endif

#ifdef HAVE_AUDIO
  // Only ask the server to send audio if there is a device that can
  // play it. Opening that device is deferred until the server actually
  // has something for us.
  if (playAudio && !headless) {
    audioOutput = AudioOutput::create();
    supportsAudio = audioOutput != nullptr;
  }
#endif

  if (enableGII && GIIInput::isSupported())
    supportsGII = true;

  if (customCompressLevel)
    setCompressLevel(::compressLevel);

  setQualityLevel(::qualityLevel);

#ifndef WIN32
  if (::ftpProtocol == "RealVNC" && ::ftpServer)
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::RealVNC);
  else if (::ftpProtocol == "Tight2")
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Tight2);
  else if (::ftpProtocol == "Tight13")
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Tight13);
  else if (::ftpProtocol == "Ultra")
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Ultra);
  else
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Unsupported);

  ftpLoop = new ViewerFtpEventLoop();
  ftpBackend = new CConnFtpBackend(this);
  ftpServer = new FtpServer(ftpLoop, ftpBackend);
#endif

  if (!headless)
    OptionsDialog::addCallback(handleOptions, this);
}

CConn::~CConn()
{
  if (desktop)
    desktop->disableGII();

#ifndef WIN32
  stopFtpServer();
  delete ftpServer;
  ftpServer = nullptr;
  delete ftpBackend;
  ftpBackend = nullptr;
  delete ftpLoop;
  ftpLoop = nullptr;
#endif

  close();

  if (!headless) {
    OptionsDialog::removeCallback(handleOptions);
    Fl::remove_timeout(handleUpdateTimeout, this);
  }

  delete chat;
  if (desktop)
    delete desktop;

  delete audioOutput;

  if (sock) {
    struct timeval now;

    sock->shutdownWrite();

    // Do a graceful close by waiting for the peer (up to 250 ms)
    // FIXME: should do this asynchronously
    gettimeofday(&now, nullptr);
    while (core::msSince(&now) < 250) {
      bool done;

      done = false;
      while (true) {
        try {
          sock->inStream().skip(sock->inStream().avail());
          if (!sock->inStream().hasData(1))
            break;
        } catch (std::exception&) {
          done = true;
          break;
        }
      }

      if (done)
        break;

  #ifdef WIN32
      Sleep(10);
  #else
      usleep(10000);
  #endif
    }

    socketWatched = false;
    socketWatchWrite = false;
    if (!headless)
      Fl::remove_fd(sock->getFd());

    delete sock;
  }
}

void CConn::connect(const char* vncServerName, network::Socket* socket)
{
  sock = socket;
  try {
    if (sock != nullptr) {
      // Use the same unbracketed IPv6 name for certificate verification
      // as we would for an outgoing connection.
      network::getHostAndPort(sock->getPeerEndpoint(), &serverHost, &serverPort);
      vlog.info(_("Accepted connection from %s port %d"),
                serverHost.c_str(), serverPort);
    } else {
#ifndef WIN32
      if (strchr(vncServerName, '/') != nullptr) {
        sock = new network::UnixSocket(vncServerName);
        serverHost = sock->getPeerAddress();
        vlog.info(_("Connected to socket %s"), serverHost.c_str());
      } else
#endif
      {
        network::getHostAndPort(vncServerName, &serverHost, &serverPort);

        sock = new network::TcpSocket(serverHost.c_str(), serverPort);
        vlog.info(_("Connected to host %s port %d"),
                  serverHost.c_str(), serverPort);
      }
    }
  } catch (std::exception& e) {
    vlog.error("%s", e.what());
    abort_connection(_("Failed to connect to \"%s\":\n\n%s"),
                     vncServerName, e.what());
    return;
  }

  socketWatched = true;
  socketWatchWrite = false;
  if (!headless)
    Fl::add_fd(sock->getFd(), FL_READ | FL_EXCEPT, socketEvent, this);

  setServerName(serverHost.c_str());
  setStreams(&sock->inStream(), &sock->outStream());

  initialiseProtocol();
}

std::string CConn::connectionInfo()
{
  std::string infoText;

  char pfStr[100];

  infoText += core::format(_("Desktop name: %.80s"), server.name());
  infoText += "\n";

  infoText += core::format(_("Host: %.80s port: %d"),
                           serverHost.c_str(), serverPort);
  infoText += "\n";

  infoText += core::format(_("Size: %d x %d"),
                           server.width(), server.height());
  infoText += "\n";

  infoText += core::format(_("Scale factor: %dx"), (int)scaleFactor);
  infoText += "\n";

  // TRANSLATORS: Will be filled in with a string describing the
  // protocol pixel format in a fairly language neutral way
  server.pf().print(pfStr, 100);
  infoText += core::format(_("Pixel format: %s"), pfStr);
  infoText += "\n";

  infoText += core::format(_("Requested encoding: %s"),
                           rfb::encodingName(getPreferredEncoding()));
  infoText += "\n";

  infoText += core::format(_("Last used encoding: %s"),
                           rfb::encodingName(lastServerEncoding));
  infoText += "\n";

  infoText += core::format(_("Line speed estimate: %d kbit/s"),
                           (int)(bpsEstimate / 1000));
  infoText += "\n";

  infoText += core::format(_("Protocol version: %d.%d"),
                           server.majorVersion, server.minorVersion);
  infoText += "\n";

  infoText += core::format(_("Security method: %s"),
                           rfb::secTypeName(csecurity->getType()));
  infoText += "\n";

#ifndef WIN32
  if (ftpServer != nullptr && ftpServer->isRunning()) {
    infoText += core::format(_("FTP server: %s"),
                             ftpServer->url().c_str());
    infoText += "\n";
  }
#endif

  return infoText;
}

unsigned CConn::getUpdateCount()
{
  return updateCount;
}

unsigned CConn::getPixelCount()
{
  return pixelCount;
}

unsigned CConn::getPosition()
{
  return sock->inStream().pos();
}

int CConn::getSocketFd() const
{
  return sock ? sock->getFd() : -1;
}

void CConn::onSocketReady()
{
  if (!sock)
    return;

  // Stop monitoring the socket for now and start processing incoming
  // data asynchronously
  socketWatched = false;
  socketWatchWrite = false;
  if (!headless)
    Fl::remove_fd(sock->getFd());
  msgTimer.start(0);

  // Coalesce data until we're fully done processing things
  getOutStream()->cork(true);
}

void CConn::ensureSocketWriteWatch()
{
  if (!sock || !socketWatched || !sock->outStream().hasBufferedData())
    return;

  if (!socketWatchWrite) {
    socketWatchWrite = true;
    if (!headless) {
      Fl::remove_fd(sock->getFd());
      Fl::add_fd(sock->getFd(), FL_READ | FL_EXCEPT | FL_WRITE, socketEvent, this);
    }
  }
}

void CConn::socketEvent(FL_SOCKET /*fd*/, void *data)
{
  CConn *cc;

  assert(data);
  cc = (CConn*)data;
  cc->onSocketReady();
}

void CConn::processNextMsg(core::Timer*)
{
  static bool recursing = false;
  bool again;

  // I don't think processMsg() is recursion safe, so add this check
  assert(!recursing);

  recursing = true;

  again = false;
  try {
    // We might have been called to flush unwritten socket data
    sock->outStream().flush();
#ifndef WIN32
    if (ftpServer != nullptr)
      ftpServer->onBackendOutputDrained();
#endif

    again = processMsg();
  } catch (rdr::end_of_stream& e) {
    vlog.info("%s", e.what());
    if (!sessionInitialized) {
      vlog.error(_("The connection was dropped by the server before "
                   "the session could be established."));
      abort_connection(_("The connection to %s was dropped by the server "
			 "before the session could be established."), getServerName());
    } else {
      disconnect();
    }
  } catch (rfb::auth_cancelled& e) {
    vlog.info("%s", e.what());
    disconnect();
  } catch (rfb::auth_error& e) {
    savedUsername.clear();
    savedPassword.clear();
    vlog.error(_("Authentication failed: %s"), e.what());
    abort_connection(_("Authentication with %s failed. Reason "
                       "given by the server:\n\n%s"), getServerName(), e.what());
  } catch (std::exception& e) {
    vlog.error("%s", e.what());
    abort_connection_unexpected(getServerName(), e);
  }

  recursing = false;

  if (again) {
    msgTimer.repeat();
    return;
  }

  // Out of data, go back to waiting

  getOutStream()->cork(false);

  bool wantWrite = sock->outStream().hasBufferedData();
  socketWatched = true;
  socketWatchWrite = wantWrite;
  if (!headless) {
    int when = FL_READ | FL_EXCEPT;
    if (wantWrite)
      when |= FL_WRITE;

    Fl::add_fd(sock->getFd(), when, socketEvent, this);
  }
}

////////////////////// CConnection callback methods //////////////////////

void CConn::getUserPasswd(std::string *user, std::string *password)
{
  const char *passwordFileName(passwordFile);
  int ret_val;

  assert(password);
  char *envUsername = getenv("VNC_USERNAME");
  char *envPassword = getenv("VNC_PASSWORD");

  if(user && envUsername && envPassword) {
    *user = envUsername;
    *password = envPassword;
    return;
  }

  if (!user && envPassword) {
    *password = envPassword;
    return;
  }

  if (user && !savedUsername.empty() && !savedPassword.empty()) {
    *user = savedUsername;
    *password = savedPassword;
    return;
  }

  if (!user && !savedPassword.empty()) {
    *password = savedPassword;
    return;
  }

  if (!user && passwordFileName[0]) {
    std::vector<uint8_t> obfPwd(8);
    FILE* fp;

    fp = fopen(passwordFileName, "rb");
    if (!fp)
      throw core::posix_error(
        core::format(_("Failed to open \"%s\""), passwordFileName),
        errno);

    obfPwd.resize(fread(obfPwd.data(), 1, obfPwd.size(), fp));
    fclose(fp);

    *password = rfb::deobfuscate(obfPwd.data(), obfPwd.size());

    return;
  }

  if (headless) {
    abort_connection(_("Authentication required in headless mode; set VNC_PASSWORD or -PasswordFile"));
    throw rfb::auth_cancelled();
  }

  ScopedBool authGuard(authPromptActive);
  AuthDialog d(isSecure(), user != nullptr, password != nullptr);
  d.show();
  while (d.shown())
    Fl::wait();
  ret_val = d.result();

  if (ret_val == 1) {
    bool keepPasswd;

    if (reconnectOnError)
      keepPasswd = d.getKeepPassword();
    else
      keepPasswd = false;

    if (user) {
      *user = d.getUser();
      if (keepPasswd)
        savedUsername = d.getUser();
    }
    *password = d.getPassword();
    if (keepPasswd)
      savedPassword = d.getPassword();
  }

  if (ret_val != 1)
    throw rfb::auth_cancelled();
}

// initDone() is called when the serverInit message has been received.  At
// this point we create the desktop window and display it (or allocate a
// headless pixel buffer).  We also tell the server the pixel format and
// encodings to use and request the first update.
void CConn::initDone()
{
  sessionInitialized = true;

  if (!headless) {
    desktop = new DesktopWindow(server.width(), server.height(), this);
  } else {
    rfb::PixelFormat headlessPF(32, 24, false, true, 255, 255, 255, 0, 8, 16);
    rfb::ManagedPixelBuffer* fb =
      new rfb::ManagedPixelBuffer(headlessPF, server.width(), server.height());
    const uint8_t black[4] = { 0, 0, 0, 0 };
    fb->fillRect(fb->getRect(), black);
    setFramebuffer(fb);
  }

  // Force a switch to the format and encoding we'd like
  updateEncoding();
  updatePixelFormat();

#ifndef WIN32
  updateFtpServer();
#endif
}

bool CConn::verifyCertificate(unsigned int status,
                              const uint8_t* certificate, size_t length)
{
#ifndef HAVE_GNUTLS
  (void)status;
  (void)certificate;
  (void)length;
  throw std::logic_error("TLS support not enabled");
#else
  const unsigned allowed_errors =
    GNUTLS_CERT_INVALID |
    GNUTLS_CERT_SIGNER_NOT_FOUND |
    GNUTLS_CERT_SIGNER_NOT_CA |
    GNUTLS_CERT_NOT_ACTIVATED |
    GNUTLS_CERT_EXPIRED |
    GNUTLS_CERT_INSECURE_ALGORITHM |
    GNUTLS_CERT_UNEXPECTED_OWNER;
  gnutls_datum_t status_str;
  unsigned int fatal_status;

  gnutls_datum_t cert_datum;
  gnutls_x509_crt_t crt;
  int err, known;

  const char *hostsDir;
  gnutls_datum_t info_datum;
  std::string info;
  size_t len;

  assert(status != 0);

  fatal_status = status & (~allowed_errors);

  if (fatal_status != 0) {
    err = gnutls_certificate_verification_status_print(fatal_status,
                                                       GNUTLS_CRT_X509,
                                                       &status_str,
                                                       0);
    if (err != GNUTLS_E_SUCCESS)
      throw rdr::tls_error(_("Failed to get certificate problem "
                             "description"), err);

    abort_connection(_("Invalid server certificate: %s"),
                     status_str.data);

    gnutls_free(status_str.data);

    return false;
  }

  err = gnutls_certificate_verification_status_print(status,
                                                     GNUTLS_CRT_X509,
                                                     &status_str,
                                                     0);
  if (err != GNUTLS_E_SUCCESS)
    throw rdr::tls_error(_("Failed to get certificate problem "
                           "description"), err);

  vlog.info(_("Server certificate problems: %s"), status_str.data);

  gnutls_free(status_str.data);

  /* Certificate has some user overridable problems, so TOFU time */

  hostsDir = core::getvncstatedir();
  if (hostsDir == nullptr) {
    throw std::runtime_error(_("Could not determine VNC state "
                               "directory path"));
  }

  std::string dbPath;
  dbPath = (std::string)hostsDir + "/x509_known_hosts";

  cert_datum.data = (uint8_t*)certificate;
  cert_datum.size = length;

  known = gnutls_verify_stored_pubkey(dbPath.c_str(), nullptr,
                                      getServerName(), nullptr,
                                      GNUTLS_CRT_X509, &cert_datum, 0);

  /* Previously known? */
  if (known == GNUTLS_E_SUCCESS) {
    vlog.info(_("Server has an existing security exception"));
    return true;
  }

  if ((known != GNUTLS_E_NO_CERTIFICATE_FOUND) &&
      (known != GNUTLS_E_CERTIFICATE_KEY_MISMATCH))
    throw rdr::tls_error(_("Failed to load list of servers with a "
                           "security exception"), known);

  gnutls_x509_crt_init(&crt);
  err = gnutls_x509_crt_import(crt, &cert_datum, GNUTLS_X509_FMT_DER);
  if (err != GNUTLS_E_SUCCESS)
    throw rdr::tls_error(_("Failed to decode server certificate"), err);

  err = gnutls_x509_crt_print(crt, GNUTLS_CRT_PRINT_ONELINE,
                              &info_datum);
  gnutls_x509_crt_deinit(crt);
  if (err != GNUTLS_E_SUCCESS)
    throw rdr::tls_error(_("Failed to format server certificate for "
                           "display"), err);

  len = strlen((char*)info_datum.data);
  for (size_t i = 0; i < len - 1; i++) {
    if (info_datum.data[i] == ',' && info_datum.data[i + 1] == ' ')
      info_datum.data[i] = '\n';
  }

  info = (const char*)info_datum.data;

  gnutls_free(info_datum.data);

  if (headless) {
    abort_connection(_("Server TLS certificate cannot be interactively approved in headless mode"));
    return false;
  }

  ScopedBool authGuard(authPromptActive);

  /* New host */
  if (known == GNUTLS_E_NO_CERTIFICATE_FOUND) {
    std::string text;

    vlog.info(_("Server host is not previously known"));
    vlog.info("%s", info.c_str());

    if (status & (GNUTLS_CERT_INVALID |
                  GNUTLS_CERT_SIGNER_NOT_FOUND |
                  GNUTLS_CERT_SIGNER_NOT_CA)) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This certificate has been signed by an unknown authority:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Unknown certificate issuer"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~(GNUTLS_CERT_INVALID |
                  GNUTLS_CERT_SIGNER_NOT_FOUND |
                  GNUTLS_CERT_SIGNER_NOT_CA);
    }

    if (status & GNUTLS_CERT_NOT_ACTIVATED) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This certificate is not yet valid:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Certificate is not yet valid"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_NOT_ACTIVATED;
    }

    if (status & GNUTLS_CERT_EXPIRED) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This certificate has expired:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Expired certificate"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_EXPIRED;
    }

    if (status & GNUTLS_CERT_INSECURE_ALGORITHM) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This certificate uses an insecure algorithm:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Insecure certificate algorithm"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_INSECURE_ALGORITHM;
    }

    if (status & GNUTLS_CERT_UNEXPECTED_OWNER) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        core::format(
          _("The specified hostname \"%s\" does not match the "
            "certificate provided by the server:"),
          getServerName()).c_str(),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Certificate hostname mismatch"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_UNEXPECTED_OWNER;
    }

    if (status != 0) {
      vlog.error("Unhandled server certificate problems: 0x%x",
                 status);
      throw std::logic_error("Unhandled server certificate problems");
    }
  } else if (known == GNUTLS_E_CERTIFICATE_KEY_MISMATCH) {
    std::string text;

    vlog.info(_("Server host certificate has changed"));
    vlog.info("%s", info.c_str());

    if (status & (GNUTLS_CERT_INVALID |
                  GNUTLS_CERT_SIGNER_NOT_FOUND |
                  GNUTLS_CERT_SIGNER_NOT_CA)) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This host is previously known with a different certificate, "
          "and the new certificate has been signed by an unknown "
          "authority:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Unexpected server certificate"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~(GNUTLS_CERT_INVALID |
                  GNUTLS_CERT_SIGNER_NOT_FOUND |
                  GNUTLS_CERT_SIGNER_NOT_CA);
    }

    if (status & GNUTLS_CERT_NOT_ACTIVATED) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This host is previously known with a different certificate, "
          "and the new certificate is not yet valid:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Unexpected server certificate"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_NOT_ACTIVATED;
    }

    if (status & GNUTLS_CERT_EXPIRED) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This host is previously known with a different certificate, "
          "and the new certificate has expired:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Unexpected server certificate"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_EXPIRED;
    }

    if (status & GNUTLS_CERT_INSECURE_ALGORITHM) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        _("This host is previously known with a different certificate, "
          "and the new certificate uses an insecure algorithm:"),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Unexpected server certificate"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_INSECURE_ALGORITHM;
    }

    if (status & GNUTLS_CERT_UNEXPECTED_OWNER) {
      text = core::format(
        "%s\n\n%s\n\n%s\n\n%s",
        core::format(
          _("This host is previously known with a different "
            "certificate, and the specified hostname \"%s\" does not "
            "match the new certificate provided by the server:"),
          getServerName()).c_str(),
        info.c_str(),
        _("Someone could be trying to impersonate the site and you "
          "should not continue."),
        _("Do you want to make an exception for this server?"));

      fl_message_title(_("Unexpected server certificate"));
      if (fl_choice("%s", nullptr, fl_cancel, _("Add exception"),
                    fltk_escape(text).c_str()) != 2)
        return false;

      status &= ~GNUTLS_CERT_UNEXPECTED_OWNER;
    }

    if (status != 0) {
      vlog.error("Unhandled server certificate problems: 0x%x",
                 status);
      throw std::logic_error("Unhandled server certificate problems");
    }
  }

  if (gnutls_store_pubkey(dbPath.c_str(), nullptr,
                          getServerName(), nullptr,
                          GNUTLS_CRT_X509, &cert_datum, 0, 0))
    vlog.error(_("Failed to store server certificate to list of "
                 "servers with a security exception"));

  vlog.info(_("Security exception added for server host"));

  return true;
#endif
}

bool CConn::verifyHostKey(const uint8_t* key, size_t length,
                          const char* fingerprint)
{
  if (headless) {
    abort_connection(_("Host key verification required in headless mode (fingerprint: %s)"),
                     fingerprint);
    return false;
  }

  ScopedBool authGuard(authPromptActive);

  std::string text = core::format(
    _("The server has provided the following identifying information:\n"
      "\n"
      "Fingerprint: %s\n"
      "\n"
      "Do you want to continue connecting to this server?"),
    fingerprint);
  fl_message_title(_("Verify server key"));
  if (fl_choice("%s", nullptr, fl_cancel, _("Continue"),
                fltk_escape(text).c_str()) != 2)
    return false;

  // FIXME: Should save this for TOFU
  (void)key;
  (void)length;

  return true;
}

void CConn::setExtendedDesktopSize(unsigned reason, unsigned result,
                                   int w, int h,
                                   const rfb::ScreenSet& layout)
{
  CConnection::setExtendedDesktopSize(reason, result, w, h, layout);

  if (desktop && (reason == rfb::reasonClient))
    desktop->setDesktopSizeDone(result);
}

// setName() is called when the desktop name changes
void CConn::setName(const char* name)
{
  CConnection::setName(name);
  if (desktop)
    desktop->updateCaption();
}

// framebufferUpdateStart() is called at the beginning of an update.
// Here we try to send out a new framebuffer update request so that the
// next update can be sent out in parallel with us decoding the current
// one.
void CConn::framebufferUpdateStart()
{
  CConnection::framebufferUpdateStart();

  inFramebufferUpdate = true;

  // For bandwidth estimate
  gettimeofday(&updateStartTime, nullptr);
  updateStartPos = sock->inStream().pos();

  // Update the screen prematurely for very slow updates
  if (desktop)
    Fl::add_timeout(1.0, handleUpdateTimeout, this);
}

// framebufferUpdateEnd() is called at the end of an update.
// For each rectangle, the FdInStream will have timed the speed
// of the connection, allowing us to select format and encoding
// appropriately, and then request another incremental update.
void CConn::framebufferUpdateEnd()
{
  unsigned long long elapsed, bps, weight;
  struct timeval now;

  CConnection::framebufferUpdateEnd();

  updateCount++;
  inFramebufferUpdate = false;
  frameSeq++;
  lastUpdateMs = steadyNowMs();

  // Calculate bandwidth everything managed to maintain during this update
  gettimeofday(&now, nullptr);
  elapsed = (now.tv_sec - updateStartTime.tv_sec) * 1000000;
  elapsed += now.tv_usec - updateStartTime.tv_usec;
  if (elapsed == 0)
    elapsed = 1;
  bps = (unsigned long long)(sock->inStream().pos() -
                             updateStartPos) * 8 *
                            1000000 / elapsed;
  // Allow this update to influence things more the longer it took, to a
  // maximum of 20% of the new value.
  weight = elapsed * 1000 / bpsEstimateWindow;
  if (weight > 200000)
    weight = 200000;
  bpsEstimate = ((bpsEstimate * (1000000 - weight)) +
                 (bps * weight)) / 1000000;

  if (desktop) {
    Fl::remove_timeout(handleUpdateTimeout, this);
    desktop->updateWindow();
  }

  // Compute new settings based on updated bandwidth values
  if (autoSelect) {
    updateEncoding();
    updateQualityLevel();
    updatePixelFormat();
  }
}

// The rest of the callbacks are fairly self-explanatory...

void CConn::bell()
{
  if (!headless)
    fl_beep();
}

bool CConn::dataRect(const core::Rect& r, int encoding)
{
  bool ret;

  if (encoding != rfb::encodingCopyRect)
    lastServerEncoding = encoding;

  ret = CConnection::dataRect(r, encoding);

  if (ret) {
    pixelCount += r.area();
    damageCount++;
  }

  return ret;
}

void CConn::setCursor(int width, int height, const core::Point& hotspot,
                      const uint8_t* data)
{
  CConnection::setCursor(width, height, hotspot, data);

  if (desktop)
    desktop->setCursor();
}

void CConn::setCursorPos(const core::Point& pos)
{
  if (desktop)
    desktop->setCursorPos(pos);
}

void CConn::setLEDState(unsigned int state)
{
  CConnection::setLEDState(state);

  if (desktop)
    desktop->setLEDState(state);
}

void CConn::handleClipboardRequest()
{
  if (hasAgentClipboard) {
    sendClipboardData(agentClipboardText.c_str());
    ensureSocketWriteWatch();
    return;
  }

  if (desktop)
    desktop->handleClipboardRequest();
}

void CConn::handleClipboardAnnounce(bool available)
{
  if (!available) {
    hasRemoteClipboardData = false;
    remoteClipboardText.clear();
  }

  if (desktop) {
    desktop->handleClipboardAnnounce(available);
  } else if (available && acceptClipboard) {
    requestClipboard();
    ensureSocketWriteWatch();
  }
}

void CConn::handleClipboardData(const char* data)
{
  remoteClipboardText = data ? data : "";
  hasRemoteClipboardData = true;
  legacyRemoteClipboard = serverClipboardIsLegacy();
  remoteClipboardSequence++;

  if (desktop)
    desktop->handleClipboardData(data);
}

void CConn::showChat()
{
  if (!desktop || !canShowChat())
    return;
  if (!chat)
    chat = new ChatDialog(this);
  unreadChat = false;
  chat->show();
}

void CConn::handleChatState(bool open)
{
  if (!desktop)
    return;
  if (chat)
    chat->updateControls();
  if (open && (!chat || !chat->shown()))
    desktop->showOverlayMessage(
      _("Remote chat opened. Choose VNC notes from the menu."));
}

void CConn::handleChatMessage(const std::string& text)
{
  if (!desktop)
    return;
  if (!chat)
    chat = new ChatDialog(this);
  chat->append(false, text);
  if (!chat->shown()) {
    unreadChat = true;
    desktop->showOverlayMessage(_("New note. Choose VNC notes from the menu."));
  }
}

void CConn::handleAudioBegin()
{
  if (audioOutput == nullptr)
    return;

  audioOutput->start();
}

void CConn::handleAudioEnd()
{
  if (audioOutput == nullptr)
    return;

  audioOutput->stop();
}

void CConn::handleAudioData(const uint8_t* data, size_t length)
{
  if (audioOutput == nullptr)
    return;

  audioOutput->play(data, length);
}

void CConn::handleGIIEnabled(uint16_t /*version*/)
{
  if (desktop != nullptr)
    desktop->enableGII();
}

void CConn::handleGIIDeviceCreated(uint32_t deviceOrigin)
{
  if (desktop != nullptr)
    desktop->handleGIIDeviceCreated(deviceOrigin);
}


////////////////////// Internal methods //////////////////////

void CConn::resizeFramebuffer()
{
  if (desktop) {
    desktop->resizeFramebuffer(server.width(), server.height());
  } else if (!getFramebuffer() ||
             (getFramebuffer()->width() != server.width()) ||
             (getFramebuffer()->height() != server.height())) {
    rfb::PixelFormat pf = getFramebuffer()
      ? getFramebuffer()->getPF()
      : rfb::PixelFormat(32, 24, false, true, 255, 255, 255, 0, 8, 16);
    rfb::ManagedPixelBuffer* fb =
      new rfb::ManagedPixelBuffer(pf, server.width(), server.height());
    setFramebuffer(fb);
  }

  resizeCount++;
  damageCount++;
  frameSeq++;
  lastUpdateMs = steadyNowMs();
}

void CConn::updateEncoding()
{
  int encNum;

  if (autoSelect)
    encNum = rfb::encodingTight;
  else
    encNum = rfb::encodingNum(::preferredEncoding.getValueStr().c_str());

  if (encNum != -1)
    setPreferredEncoding(encNum);
}

void CConn::updateCompressLevel()
{
  if (customCompressLevel)
    setCompressLevel(::compressLevel);
  else
    setCompressLevel(-1);
}

void CConn::updateQualityLevel()
{
  int newQualityLevel;

  if (!autoSelect)
    newQualityLevel = ::qualityLevel;
  else {
    // Above 16Mbps (i.e. LAN), we choose the second highest JPEG
    // quality, which should be perceptually lossless. If the bandwidth
    // is below that, we choose a more lossy JPEG quality.

    if (bpsEstimate > 16000000)
      newQualityLevel = 8;
    else
      newQualityLevel = 6;

    if (newQualityLevel != getQualityLevel()) {
      vlog.info(_("Throughput %d kbit/s - changing to quality %d"),
                (int)(bpsEstimate/1000), newQualityLevel);
    }
  }

  setQualityLevel(newQualityLevel);
}

void CConn::updatePixelFormat()
{
  bool useFullColour;
  rfb::PixelFormat pf, fullColourPF;

  useFullColour = fullColour;

  fullColourPF = getFramebuffer()->getPF();

  // If the bandwidth drops below 256 Kbps, we switch to palette mode.
  if (autoSelect) {
    useFullColour = (bpsEstimate > 256000);
    if (useFullColour != (server.pf() == fullColourPF)) {
      if (useFullColour)
        vlog.info(_("Throughput %d kbit/s - full color is now enabled"),
                  (int)(bpsEstimate/1000));
      else
        vlog.info(_("Throughput %d kbit/s - full color is now disabled"),
                  (int)(bpsEstimate/1000));
    }
  }

  if (useFullColour) {
    pf = fullColourPF;
  } else {
    if (lowColourLevel == 0)
      pf = verylowColourPF;
    else if (lowColourLevel == 1)
      pf = lowColourPF;
    else
      pf = mediumColourPF;
  }

  if (pf != server.pf()) {
    char str[256];
    pf.print(str, 256);
    vlog.info(_("Using pixel format %s"),str);
    setPF(pf);
  }
}

void CConn::handleOptions(void *data)
{
  CConn *self = (CConn*)data;

  self->updateEncoding();
  self->updateCompressLevel();
  self->updateQualityLevel();
  self->updatePixelFormat();
  self->chatReadOnly = ::viewOnly;
  if (self->chat)
    self->chat->updateControls();
#ifndef WIN32
  self->updateFtpServer();
#endif

  if (enableGII && GIIInput::isSupported()) {
    if (!self->supportsGII) {
      self->supportsGII = true;
      if (self->state() == rfb::CConnection::RFBSTATE_NORMAL) {
        try {
          self->updateEncodings();
        } catch (std::exception& e) {
          vlog.error("%s", e.what());
          abort_connection_unexpected(self->getServerName(), e);
          return;
        }
      }
    }
    if (self->server.supportsGII && (self->desktop != nullptr))
      self->desktop->enableGII();
  } else {
    // Keep accepting GII replies for requests sent before disabling input.
    if (self->desktop != nullptr)
      self->desktop->disableGII();
  }
}

void CConn::handleUpdateTimeout(void *data)
{
  CConn *self = (CConn *)data;

  assert(self);

  if (self->desktop)
    self->desktop->updateWindow();

  Fl::repeat_timeout(1.0, handleUpdateTimeout, data);
}

////////////////////// Agent bridge methods //////////////////////

void CConn::setAgentBridge(AgentBridge* bridge)
{
  agentBridge = bridge;
}

bool CConn::isSessionReady()
{
  return sessionInitialized &&
         (state() == rfb::CConnection::RFBSTATE_NORMAL) &&
         (getFramebuffer() != nullptr);
}

void CConn::setAgentPaused(bool paused, const char* reason)
{
  if (agentPaused == paused)
    return;

  agentPaused = paused;
  agentPauseReason = paused ? (reason ? reason : "operator") : "";
  if (paused)
    releaseAgentKeys();

  vlog.info(paused ? _("Agent input paused") : _("Agent input resumed"));

  if (desktop) {
    desktop->updateCaption();
    desktop->updateAgentOverlay();
    if (paused && reason && strcmp(reason, "human_takeover") == 0) {
      desktop->showNotification(_("Human takeover - agent paused (press shortcut+P to resume)"));
    } else {
      desktop->showNotification(paused ? _("Agent input paused")
                                       : _("Agent input resumed"));
    }
  }
}

bool CConn::isAgentOverlayEnabled() const
{
  return (bool)agentOverlay || (bool)agentCollaborate;
}

void CConn::setAgentOverlayState(const std::string& st,
                                 const std::string& action,
                                 const std::string& intent,
                                 bool hasPoint, int x, int y,
                                 bool hasEndPoint, int endX, int endY,
                                 bool triggerPulse,
                                 uint16_t buttonMask)
{
  overlayState.state = st.empty() ? "idle" : st;
  overlayState.action = action;
  overlayState.intent = intent;
  overlayState.hasPoint = hasPoint;
  overlayState.x = x;
  overlayState.y = y;
  overlayState.hasEndPoint = hasEndPoint;
  overlayState.endX = endX;
  overlayState.endY = endY;
  overlayState.buttonMask = buttonMask;
  if (triggerPulse)
    overlayState.triggerPulse = true;
  overlayState.seq++;

  if (desktop)
    desktop->updateAgentOverlay();
}

void CConn::clearAgentOverlayState()
{
  overlayState = AgentOverlayState();
  overlayState.seq++;

  if (desktop)
    desktop->updateAgentOverlay();
}

void CConn::notifyHumanInput()
{
  humanActionCount++;
  lastHumanInputMs = steadyNowMs();

  if (hasAgentBridge() && agentCollaborate && !agentPaused)
    setAgentPaused(true, "human_takeover");
}

void CConn::pushUserMessage(const std::string& msg)
{
  if (msg.empty())
    return;

  while (userMessages.size() >= 32)
    userMessages.pop_front();
  userMessages.push_back(msg);

  vlog.info(_("Queued collaborative note for agent (%u bytes)"),
            (unsigned)msg.size());

  if (desktop)
    desktop->showNotification(_("Collaborative note queued for agent"));
}

std::vector<std::string> CConn::drainUserMessages()
{
  std::vector<std::string> out;
  out.reserve(userMessages.size());
  while (!userMessages.empty()) {
    out.push_back(userMessages.front());
    userMessages.pop_front();
  }
  return out;
}

void CConn::refreshAgentOverlayDisplay()
{
  if (desktop)
    desktop->updateAgentOverlay();
}

bool CConn::captureFramebuffer(bool rgba32,
                                 int* outWidth, int* outHeight,
                                 int* outStrideBytes,
                                 int* outFbBpp, int* outFbDepth,
                                 std::vector<uint8_t>* outPixels)
{
  if (!isSessionReady() || !outPixels)
    return false;

  // Ensure DecodeManager worker threads have committed all active rectangles
  // before reading the framebuffer on the main thread.
  flushDecoder();

  rfb::ModifiablePixelBuffer* fb = getFramebuffer();
  int w = fb->width();
  int h = fb->height();
  if ((w <= 0) || (h <= 0))
    return false;

  int stridePixels = 0;
  const uint8_t* src = fb->getBuffer(fb->getRect(), &stridePixels);
  const rfb::PixelFormat& srcPF = fb->getPF();

  if (rgba32) {
    static const rfb::PixelFormat rgbaPF(32, 24, false, true,
                                         255, 255, 255, 0, 8, 16);
    size_t byteCount = (size_t)w * (size_t)h * 4;
    outPixels->resize(byteCount);
    rgbaPF.bufferFromBuffer(outPixels->data(), srcPF, src, w, h, w, stridePixels);
    for (size_t i = 3; i < byteCount; i += 4)
      (*outPixels)[i] = 0xff;
    if (outStrideBytes)
      *outStrideBytes = w * 4;
  } else {
    size_t byteCount = (size_t)w * (size_t)h * 3;
    outPixels->resize(byteCount);
    srcPF.rgbFromBuffer(outPixels->data(), src, w, stridePixels, h);
    if (outStrideBytes)
      *outStrideBytes = w * 3;
  }

  if (outWidth)
    *outWidth = w;
  if (outHeight)
    *outHeight = h;
  if (outFbBpp)
    *outFbBpp = srcPF.bpp;
  if (outFbDepth)
    *outFbDepth = srcPF.depth;

  return true;
}

void CConn::injectPointerEvent(int x, int y, uint16_t buttonMask)
{
  bool pressed = (buttonMask != 0) && (buttonMask != lastAgentButtonMask);
  lastAgentButtonMask = buttonMask;

  sendPointerEvent(core::Point(x, y), buttonMask);
  ensureSocketWriteWatch();

  if (desktop && isAgentOverlayEnabled()) {
    overlayState.hasPoint = true;
    overlayState.x = x;
    overlayState.y = y;
    overlayState.buttonMask = buttonMask;
    if (pressed) {
      if (overlayState.state == "idle")
        overlayState.state = "acting";
      if (overlayState.action.empty()) {
        if (buttonMask & 4)
          overlayState.action = "right_click";
        else if (buttonMask & 2)
          overlayState.action = "middle_click";
        else if (buttonMask & 0x78)
          overlayState.action = "scroll";
        else
          overlayState.action = "click";
      }
      overlayState.triggerPulse = true;
    }
    overlayState.seq++;
    desktop->updateAgentOverlay();
  }
}

void CConn::injectKeyEvent(uint32_t keysym, uint32_t keycode, bool down)
{
  if (down) {
    int id;
    std::map<uint32_t, int>::const_iterator it = agentDownKeys.find(keysym);
    if (it != agentDownKeys.end()) {
      id = it->second;
    } else {
      if (nextAgentKeyCode >= 0x7ffffff0)
        nextAgentKeyCode = 0x40000000;
      id = nextAgentKeyCode++;
      agentDownKeys[keysym] = id;
    }
    sendKeyPress(id, keycode, keysym);
  } else {
    std::map<uint32_t, int>::iterator it = agentDownKeys.find(keysym);
    if (it != agentDownKeys.end()) {
      int id = it->second;
      agentDownKeys.erase(it);
      sendKeyRelease(id);
    } else {
      writer()->writeKeyEvent(keysym, keycode, false);
    }
  }
  ensureSocketWriteWatch();

  if (down && desktop && isAgentOverlayEnabled() &&
      overlayState.state == "idle") {
    overlayState.state = "acting";
    overlayState.action = "key";
    overlayState.seq++;
    desktop->updateAgentOverlay();
  }
}

size_t CConn::injectText(const std::string& utf8Text)
{
  size_t sent = 0;
  const char* ptr = utf8Text.c_str();
  size_t rem = utf8Text.size();

  while (rem > 0) {
    unsigned ucs = 0;
    size_t consumed = core::utf8ToUCS4(ptr, rem, &ucs);
    if (consumed == 0)
      break;
    ptr += consumed;
    rem -= consumed;

    uint32_t keysym = 0;
    if (ucs == '\r') {
      if ((rem > 0) && (*ptr == '\n')) {
        ptr++;
        rem--;
      }
      keysym = XK_Return;
    } else if (ucs == '\n') {
      keysym = XK_Return;
    } else if (ucs == '\t') {
      keysym = XK_Tab;
    } else if (ucs == '\b') {
      keysym = XK_BackSpace;
    } else if (ucs == 0x1b) {
      keysym = XK_Escape;
    } else {
      keysym = ucs2keysym(ucs);
    }

    if (keysym != 0) {
      writer()->writeKeyEvent(keysym, 0, true);
      writer()->writeKeyEvent(keysym, 0, false);
      sent++;
    }
  }

  ensureSocketWriteWatch();

  if (!utf8Text.empty() && desktop && isAgentOverlayEnabled() &&
      overlayState.state == "idle") {
    overlayState.state = "acting";
    overlayState.action = "type";
    overlayState.seq++;
    desktop->updateAgentOverlay();
  }

  return sent;
}

void CConn::injectClipboard(const std::string& utf8Text)
{
  agentClipboardText = core::convertLF(utf8Text.c_str(), utf8Text.size());
  hasAgentClipboard = true;
  announceClipboard(true);
  ensureSocketWriteWatch();
}

bool CConn::getRemoteClipboard(std::string* outText) const
{
  if (!hasRemoteClipboardData)
    return false;
  if (outText)
    *outText = remoteClipboardText;
  return true;
}

void CConn::releaseAgentKeys()
{
  if (agentDownKeys.empty())
    return;

  while (!agentDownKeys.empty()) {
    std::map<uint32_t, int>::iterator it = agentDownKeys.begin();
    int id = it->second;
    agentDownKeys.erase(it);
    try {
      if (isConnected() && writer())
        sendKeyRelease(id);
    } catch (std::exception& e) {
      vlog.error(_("Failed releasing synthetic key: %s"), e.what());
      break;
    }
  }
  ensureSocketWriteWatch();
}

void CConn::clearAgentClipboardOwnership()
{
  hasAgentClipboard = false;
  agentClipboardText.clear();
}

////////////////////// FTP server bridge methods //////////////////////

#ifndef WIN32
bool CConn::startFtpServer(std::string* errorMsg)
{
  if (ftpServer == nullptr)
    return false;

  FtpServerConfig cfg;
  cfg.bindAddress = ::ftpBindAddress.getValueStr();
  cfg.port = ::ftpPort;
  cfg.username = ::ftpUsername.getValueStr();
  cfg.password = ::ftpPassword.getValueStr();

  return ftpServer->start(cfg, errorMsg);
}

void CConn::stopFtpServer()
{
  if (ftpServer != nullptr)
    ftpServer->stop();
}

void CConn::updateFtpServer()
{
  if (::ftpProtocol == "RealVNC")
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::RealVNC);
  else if (::ftpProtocol == "Tight2")
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Tight2);
  else if (::ftpProtocol == "Tight13")
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Tight13);
  else if (::ftpProtocol == "Ultra")
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Ultra);
  else
    fileTransferClient().setPreferredProtocol(rfb::FileTransferProtocol::Unsupported);

  if (!::ftpServer) {
    stopFtpServer();
    return;
  }

  if (ftpServer == nullptr)
    return;

  std::string desiredHost = ::ftpBindAddress.getValueStr();
  if (desiredHost.empty())
    desiredHost = "127.0.0.1";
  int desiredPort = ::ftpPort;

  if (ftpServer->isRunning()) {
    bool sameHost = (desiredHost == ftpServer->listenHost());
    bool samePort = (desiredPort == 0 || desiredPort == ftpServer->listenPort());
    if (sameHost && samePort)
      return;
  }

  std::string err;
  if (!startFtpServer(&err)) {
    vlog.error("%s", err.c_str());
    if (desktop != nullptr)
      desktop->showOverlayMessage(err.c_str());
  }
}

bool CConn::isFtpServerRunning() const
{
  return ftpServer != nullptr && ftpServer->isRunning();
}

std::string CConn::ftpServerUrl() const
{
  if (ftpServer == nullptr || !ftpServer->isRunning())
    return "";
  return ftpServer->url();
}
#endif

void CConn::flushOutput()
{
  if (sock == nullptr)
    return;
  try {
    sock->outStream().flush();
    if (sock->outStream().hasBufferedData() && !msgTimer.isStarted())
      ensureSocketWriteWatch();
  } catch (std::exception& e) {
    vlog.error("%s", e.what());
    abort_connection_unexpected(getServerName(), e);
  }
}

#ifndef WIN32
bool CConn::isOutputCongested() const
{
  if (sock == nullptr)
    return false;
  rdr::BufferedOutStream* bos =
    dynamic_cast<rdr::BufferedOutStream*>(&sock->outStream());
  return bos != nullptr && bos->bufferedSize() >= 262144;
}

void CConn::collectFtpPollFds(std::vector<struct pollfd>* outFds,
                              int* nextTimeoutMs) const
{
  if (ftpLoop != nullptr)
    static_cast<const ViewerFtpEventLoop*>(ftpLoop)->collectPollFds(
      outFds, nextTimeoutMs);
}

void CConn::handleFtpPollEvents(const std::vector<struct pollfd>& pfds,
                                size_t startIdx)
{
  if (ftpLoop != nullptr)
    static_cast<ViewerFtpEventLoop*>(ftpLoop)->handlePollEvents(
      pfds, startIdx);
}
#endif
