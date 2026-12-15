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

#include "ScrcpyServerDownloader.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

#include <core/Exception.h>
#include <core/LogWriter.h>
#include <core/string.h>
#include <core/xdgdirs.h>

#ifdef HAVE_LIBCURL
#include <curl/curl.h>
#endif

#ifdef HAVE_NETTLE
#include <nettle/sha2.h>
#include <nettle/version.h>
#endif

#ifndef PACKAGE_VERSION
#define PACKAGE_VERSION "dev"
#endif

static core::LogWriter vlog("ScrcpyServerDownloader");

const char* const ScrcpyServerDownloader::kDefaultReleasesBaseUrl =
  "https://github.com/Genymobile/scrcpy/releases";
const size_t ScrcpyServerDownloader::kDefaultMaxServerBytes;
const size_t ScrcpyServerDownloader::kMaxMetadataBytes;

namespace {

static const char* const kAssetPrefix = "scrcpy-server-";
static const size_t kMinZipBytes = 22;

std::string stripTrailingSlashes(std::string s)
{
  while (s.size() > 1 && s.back() == '/')
    s.pop_back();
  return s;
}

std::vector<std::string> splitVersionComponents(const std::string& tag)
{
  size_t start = (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) ? 1 : 0;
  std::vector<std::string> parts;
  size_t pos = start;
  while (pos <= tag.size()) {
    size_t dot = tag.find('.', pos);
    if (dot == std::string::npos) {
      parts.push_back(tag.substr(pos));
      break;
    }
    parts.push_back(tag.substr(pos, dot - pos));
    pos = dot + 1;
  }
  return parts;
}

std::string trimLeadingZeros(const std::string& s)
{
  size_t first = 0;
  while (first < s.size() && s[first] == '0')
    ++first;
  return s.substr(first);
}

class FdGuard {
public:
  explicit FdGuard(int fd = -1) : fd_(fd) {}
  ~FdGuard()
  {
    if (fd_ >= 0)
      ::close(fd_);
  }

  int get() const { return fd_; }

  int closeChecked()
  {
    if (fd_ < 0)
      return 0;
    int fd = fd_;
    fd_ = -1;
    int rc = ::close(fd);
    return rc;
  }

  FdGuard(const FdGuard&) = delete;
  FdGuard& operator=(const FdGuard&) = delete;

private:
  int fd_;
};

class DirGuard {
public:
  explicit DirGuard(DIR* dir) : dir_(dir) {}
  ~DirGuard()
  {
    if (dir_ != nullptr)
      ::closedir(dir_);
  }

  DIR* get() const { return dir_; }

  DirGuard(const DirGuard&) = delete;
  DirGuard& operator=(const DirGuard&) = delete;

private:
  DIR* dir_;
};

class TempFileGuard {
public:
  explicit TempFileGuard(const std::string& path)
    : path_(path), armed_(true)
  {}
  ~TempFileGuard()
  {
    if (armed_ && !path_.empty())
      ::unlink(path_.c_str());
  }

  void disarm() { armed_ = false; }

  TempFileGuard(const TempFileGuard&) = delete;
  TempFileGuard& operator=(const TempFileGuard&) = delete;

private:
  std::string path_;
  bool armed_;
};

void ensureCacheDir(const std::string& dir)
{
  if (core::mkdir_p(dir.c_str(), 0700) != 0 && errno != EEXIST)
    throw core::posix_error(
      core::format("Failed to create cache directory '%s'", dir.c_str()),
      errno);

  struct stat st;
  if (::stat(dir.c_str(), &st) != 0)
    throw core::posix_error(
      core::format("Failed to stat cache directory '%s'", dir.c_str()),
      errno);
  if (!S_ISDIR(st.st_mode))
    throw std::runtime_error(
      core::format("Cache path '%s' is not a directory", dir.c_str()));
}

#ifdef HAVE_LIBCURL

struct LookupError : public std::runtime_error {
  explicit LookupError(const std::string& msg)
    : std::runtime_error(msg)
  {}
};

class CurlGuard {
public:
  explicit CurlGuard(CURL* curl) : curl_(curl) {}
  ~CurlGuard()
  {
    if (curl_ != nullptr)
      curl_easy_cleanup(curl_);
  }

  CURL* get() const { return curl_; }

  CurlGuard(const CurlGuard&) = delete;
  CurlGuard& operator=(const CurlGuard&) = delete;

private:
  CURL* curl_;
};

std::once_flag gCurlInitOnce;
CURLcode gCurlInitCode = CURLE_OK;

void initCurlGlobal()
{
  std::call_once(gCurlInitOnce, []() {
    gCurlInitCode = curl_global_init(CURL_GLOBAL_DEFAULT);
  });
  if (gCurlInitCode != CURLE_OK)
    throw std::runtime_error(
      core::format("Failed to initialize libcurl: %s",
                   curl_easy_strerror(gCurlInitCode)));
}

template <typename T>
void setCurlOpt(CURL* curl, CURLoption opt, T value)
{
  CURLcode rc = curl_easy_setopt(curl, opt, value);
  if (rc != CURLE_OK)
    throw std::runtime_error(
      core::format("curl_easy_setopt(%d) failed: %s",
                   static_cast<int>(opt), curl_easy_strerror(rc)));
}

void configureEasyHandle(CURL* curl,
                         const std::string& url,
                         const ScrcpyServerDownloader::Options& options,
                         char* errBuf,
                         bool followRedirects,
                         size_t maxBytes)
{
  errBuf[0] = '\0';
  curl_off_t maxFileSize =
    maxBytes > static_cast<size_t>(std::numeric_limits<curl_off_t>::max())
      ? std::numeric_limits<curl_off_t>::max()
      : static_cast<curl_off_t>(maxBytes);

  std::string userAgent = std::string("tigervnc-scrcpyvncserver/") + PACKAGE_VERSION;

  setCurlOpt(curl, CURLOPT_ERRORBUFFER, errBuf);
  setCurlOpt(curl, CURLOPT_URL, url.c_str());
  setCurlOpt(curl, CURLOPT_NOSIGNAL, 1L);
  setCurlOpt(curl, CURLOPT_USERAGENT, userAgent.c_str());
  setCurlOpt(curl, CURLOPT_CONNECTTIMEOUT, options.connectTimeoutSec);
  setCurlOpt(curl, CURLOPT_TIMEOUT, options.timeoutSec);
  setCurlOpt(curl, CURLOPT_FAILONERROR, 0L);
  setCurlOpt(curl, CURLOPT_FOLLOWLOCATION, followRedirects ? 1L : 0L);
  setCurlOpt(curl, CURLOPT_MAXREDIRS, 5L);
  setCurlOpt(curl, CURLOPT_MAXFILESIZE_LARGE, maxFileSize);
  setCurlOpt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
  setCurlOpt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

#if LIBCURL_VERSION_NUM >= 0x075500
  const char* protos = options.httpsOnly ? "https" : "http,https";
  setCurlOpt(curl, CURLOPT_PROTOCOLS_STR, protos);
  setCurlOpt(curl, CURLOPT_REDIR_PROTOCOLS_STR, protos);
#else
  long protos = options.httpsOnly ? CURLPROTO_HTTPS
                                  : (CURLPROTO_HTTP | CURLPROTO_HTTPS);
  setCurlOpt(curl, CURLOPT_PROTOCOLS, protos);
  setCurlOpt(curl, CURLOPT_REDIR_PROTOCOLS, protos);
#endif
}

struct MemoryWriteContext {
  MemoryWriteContext(size_t maxBytesIn, bool discardIn)
    : maxBytes(maxBytesIn),
      totalBytes(0),
      discard(discardIn),
      failed(false)
  {}

  size_t maxBytes;
  size_t totalBytes;
  bool discard;
  bool failed;
  std::string error;
  std::string body;
};

size_t writeMemoryCallback(char* ptr, size_t size, size_t nmemb, void* userdata)
{
  auto* ctx = static_cast<MemoryWriteContext*>(userdata);
  if (ctx->failed)
    return 0;

  if (size != 0 && nmemb > std::numeric_limits<size_t>::max() / size) {
    ctx->failed = true;
    ctx->error = "Response chunk size overflow";
    return 0;
  }

  size_t n = size * nmemb;
  if (n > ctx->maxBytes || ctx->totalBytes > ctx->maxBytes - n) {
    ctx->failed = true;
    ctx->error = core::format("Response exceeds maximum allowed size (%zu bytes)",
                              ctx->maxBytes);
    return 0;
  }

  ctx->totalBytes += n;
  if (!ctx->discard && n > 0)
    ctx->body.append(ptr, n);
  return n;
}

struct FileWriteContext {
  FileWriteContext(int fdIn, size_t maxBytesIn)
    : fd(fdIn),
      maxBytes(maxBytesIn),
      totalBytes(0),
      magicBytes(0),
      failed(false)
  {
    std::memset(magic, 0, sizeof(magic));
#ifdef HAVE_NETTLE
    sha256_init(&sha256);
#endif
  }

  int fd;
  size_t maxBytes;
  size_t totalBytes;
  uint8_t magic[4];
  size_t magicBytes;
  bool failed;
  std::string error;
#ifdef HAVE_NETTLE
  struct sha256_ctx sha256;
#endif
};

size_t writeFileCallback(char* ptr, size_t size, size_t nmemb, void* userdata)
{
  auto* ctx = static_cast<FileWriteContext*>(userdata);
  if (ctx->failed)
    return 0;

  if (size != 0 && nmemb > std::numeric_limits<size_t>::max() / size) {
    ctx->failed = true;
    ctx->error = "Download chunk size overflow";
    return 0;
  }

  size_t n = size * nmemb;
  if (n > ctx->maxBytes || ctx->totalBytes > ctx->maxBytes - n) {
    ctx->failed = true;
    ctx->error = core::format("Download exceeds maximum allowed size (%zu bytes)",
                              ctx->maxBytes);
    return 0;
  }

  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(ptr);
  size_t magicCopy = std::min(n, sizeof(ctx->magic) - ctx->magicBytes);
  if (magicCopy > 0) {
    std::memcpy(ctx->magic + ctx->magicBytes, bytes, magicCopy);
    ctx->magicBytes += magicCopy;
  }

#ifdef HAVE_NETTLE
  if (n > 0)
    sha256_update(&ctx->sha256, n, bytes);
#endif

  size_t offset = 0;
  while (offset < n) {
    ssize_t written = ::write(ctx->fd, bytes + offset, n - offset);
    if (written < 0) {
      if (errno == EINTR)
        continue;
      ctx->failed = true;
      ctx->error = core::format("Failed writing downloaded file: %s",
                                std::strerror(errno));
      return 0;
    }
    if (written == 0) {
      ctx->failed = true;
      ctx->error = "Short write (0 bytes) while saving downloaded file";
      return 0;
    }
    offset += static_cast<size_t>(written);
  }

  ctx->totalBytes += n;
  return n;
}

std::string formatCurlError(CURLcode rc, const char* errBuf)
{
  if (errBuf != nullptr && errBuf[0] != '\0')
    return errBuf;
  return curl_easy_strerror(rc);
}

std::string resolveLatestTag(const std::string& baseUrl,
                             const ScrcpyServerDownloader::Options& options)
{
  std::string latestUrl = baseUrl + "/latest";

  CurlGuard curl(curl_easy_init());
  if (curl.get() == nullptr)
    throw std::runtime_error("curl_easy_init() failed");

  char errBuf[CURL_ERROR_SIZE];
  configureEasyHandle(curl.get(), latestUrl, options, errBuf,
                      false, ScrcpyServerDownloader::kMaxMetadataBytes);

  MemoryWriteContext ctx(ScrcpyServerDownloader::kMaxMetadataBytes, true);
  setCurlOpt(curl.get(), CURLOPT_WRITEFUNCTION, writeMemoryCallback);
  setCurlOpt(curl.get(), CURLOPT_WRITEDATA, static_cast<void*>(&ctx));

  CURLcode rc = curl_easy_perform(curl.get());
  if (ctx.failed)
    throw LookupError(ctx.error);
  if (rc != CURLE_OK) {
    std::string detail = formatCurlError(rc, errBuf);
    if (rc == CURLE_UNSUPPORTED_PROTOCOL || rc == CURLE_URL_MALFORMAT)
      throw std::runtime_error(
        core::format("Invalid scrcpy release URL '%s': %s",
                     latestUrl.c_str(), detail.c_str()));
    throw LookupError(
      core::format("Failed to query '%s': %s",
                   latestUrl.c_str(), detail.c_str()));
  }

  long httpCode = 0;
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
  if (httpCode == 301 || httpCode == 302 || httpCode == 303 ||
      httpCode == 307 || httpCode == 308) {
    char* redirectUrl = nullptr;
    curl_easy_getinfo(curl.get(), CURLINFO_REDIRECT_URL, &redirectUrl);
    std::string location = (redirectUrl != nullptr) ? redirectUrl : "";
    std::string tag =
      ScrcpyServerDownloader::parseReleaseTagFromLocation(location, baseUrl);
    if (tag.empty())
      throw std::runtime_error(
        core::format("Unexpected redirect location '%s' from '%s'",
                     location.c_str(), latestUrl.c_str()));
    return tag;
  }

  if (httpCode == 429 || (httpCode >= 500 && httpCode <= 599))
    throw LookupError(
      core::format("HTTP %ld from '%s'", httpCode, latestUrl.c_str()));

  throw std::runtime_error(
    core::format("Unexpected HTTP %ld from '%s' (expected redirect to release tag)",
                 httpCode, latestUrl.c_str()));
}

std::string fetchMetadataText(const std::string& url,
                              const ScrcpyServerDownloader::Options& options)
{
  CurlGuard curl(curl_easy_init());
  if (curl.get() == nullptr)
    throw std::runtime_error("curl_easy_init() failed");

  char errBuf[CURL_ERROR_SIZE];
  configureEasyHandle(curl.get(), url, options, errBuf,
                      true, ScrcpyServerDownloader::kMaxMetadataBytes);

  MemoryWriteContext ctx(ScrcpyServerDownloader::kMaxMetadataBytes, false);
  setCurlOpt(curl.get(), CURLOPT_WRITEFUNCTION, writeMemoryCallback);
  setCurlOpt(curl.get(), CURLOPT_WRITEDATA, static_cast<void*>(&ctx));

  CURLcode rc = curl_easy_perform(curl.get());
  if (ctx.failed)
    throw std::runtime_error(
      core::format("Failed to download '%s': %s",
                   url.c_str(), ctx.error.c_str()));
  if (rc != CURLE_OK)
    throw std::runtime_error(
      core::format("Failed to download '%s': %s",
                   url.c_str(), formatCurlError(rc, errBuf).c_str()));

  long httpCode = 0;
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
  if (httpCode != 200)
    throw std::runtime_error(
      core::format("HTTP %ld while downloading '%s'", httpCode, url.c_str()));

  return ctx.body;
}

#endif // HAVE_LIBCURL

} // namespace

std::string ScrcpyServerDownloader::defaultCacheDir()
{
  const char* xdgCache = ::getenv("XDG_CACHE_HOME");
  if (xdgCache != nullptr && xdgCache[0] == '/')
    return stripTrailingSlashes(xdgCache) + "/tigervnc";

  const char* home = core::getuserhomedir();
  if (home != nullptr && home[0] != '\0')
    return stripTrailingSlashes(home) + "/.cache/tigervnc";

  return "";
}

bool ScrcpyServerDownloader::isValidReleaseTag(const std::string& tag)
{
  if (tag.size() < 4 || tag.size() > 32 || tag[0] != 'v')
    return false;

  int dots = 0;
  size_t partLen = 0;
  for (size_t i = 1; i < tag.size(); ++i) {
    unsigned char ch = static_cast<unsigned char>(tag[i]);
    if (ch >= '0' && ch <= '9') {
      ++partLen;
    } else if (ch == '.') {
      if (partLen == 0)
        return false;
      ++dots;
      partLen = 0;
    } else {
      return false;
    }
  }

  return partLen > 0 && dots >= 1 && dots <= 3;
}

std::string ScrcpyServerDownloader::parseReleaseTagFromLocation(
  const std::string& location,
  const std::string& releasesBaseUrl)
{
  std::string base = stripTrailingSlashes(releasesBaseUrl);
  if (base.empty())
    return "";

  std::string loc = location;
  size_t qpos = loc.find_first_of("?#");
  if (qpos != std::string::npos)
    loc.erase(qpos);
  loc = stripTrailingSlashes(loc);

  std::string prefix = base + "/tag/";
  if (loc.size() <= prefix.size() || loc.compare(0, prefix.size(), prefix) != 0)
    return "";

  std::string tag = loc.substr(prefix.size());
  return isValidReleaseTag(tag) ? tag : "";
}

int ScrcpyServerDownloader::compareReleaseTags(const std::string& a,
                                                 const std::string& b)
{
  std::vector<std::string> pa = splitVersionComponents(a);
  std::vector<std::string> pb = splitVersionComponents(b);
  size_t count = std::max(pa.size(), pb.size());

  for (size_t i = 0; i < count; ++i) {
    std::string sa = trimLeadingZeros(i < pa.size() ? pa[i] : "0");
    std::string sb = trimLeadingZeros(i < pb.size() ? pb[i] : "0");
    if (sa.size() != sb.size())
      return sa.size() < sb.size() ? -1 : 1;
    int cmp = sa.compare(sb);
    if (cmp != 0)
      return cmp < 0 ? -1 : 1;
  }

  return 0;
}

std::string ScrcpyServerDownloader::parseSha256Sums(const std::string& content,
                                                    const std::string& assetName)
{
  if (assetName.empty())
    return "";

  std::string foundDigest;
  size_t pos = 0;
  while (pos < content.size()) {
    size_t nl = content.find('\n', pos);
    std::string line = (nl == std::string::npos)
                         ? content.substr(pos)
                         : content.substr(pos, nl - pos);
    pos = (nl == std::string::npos) ? content.size() : nl + 1;

    if (!line.empty() && line.back() == '\r')
      line.pop_back();

    if (line.size() <= 66 || line[64] != ' ' ||
        (line[65] != ' ' && line[65] != '*'))
      continue;

    if (line.compare(66, line.size() - 66, assetName) != 0)
      continue;

    bool validHex = true;
    std::string digest;
    digest.reserve(64);
    for (size_t i = 0; i < 64; ++i) {
      unsigned char ch = static_cast<unsigned char>(line[i]);
      if (!std::isxdigit(ch)) {
        validHex = false;
        break;
      }
      digest.push_back(static_cast<char>(std::tolower(ch)));
    }
    if (!validHex)
      continue;

    if (!foundDigest.empty() && foundDigest != digest)
      return "";
    foundDigest = digest;
  }

  return foundDigest;
}

bool ScrcpyServerDownloader::isValidServerJar(const std::string& path,
                                              size_t maxBytes)
{
  int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return false;
  FdGuard fdGuard(fd);

  struct stat st;
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    return false;
  if (st.st_size < static_cast<off_t>(kMinZipBytes) ||
      static_cast<uint64_t>(st.st_size) > static_cast<uint64_t>(maxBytes))
    return false;

  uint8_t magic[4];
  size_t total = 0;
  while (total < sizeof(magic)) {
    ssize_t n = ::read(fd, magic + total, sizeof(magic) - total);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    if (n == 0)
      return false;
    total += static_cast<size_t>(n);
  }

  return magic[0] == 0x50 && magic[1] == 0x4b &&
         magic[2] == 0x03 && magic[3] == 0x04;
}

std::string ScrcpyServerDownloader::findLatestCached(const std::string& cacheDir,
                                                     size_t maxBytes)
{
  if (cacheDir.empty())
    return "";

  std::string dirPath = stripTrailingSlashes(cacheDir);
  DirGuard dir(::opendir(dirPath.c_str()));
  if (dir.get() == nullptr)
    return "";

  const size_t prefixLen = std::strlen(kAssetPrefix);
  std::string bestTag;
  std::string bestPath;

  struct dirent* ent;
  while ((ent = ::readdir(dir.get())) != nullptr) {
    std::string name(ent->d_name);
    if (name.size() <= prefixLen ||
        name.compare(0, prefixLen, kAssetPrefix) != 0)
      continue;

    std::string tag = name.substr(prefixLen);
    if (!isValidReleaseTag(tag))
      continue;

    std::string candidate = dirPath + "/" + name;
    if (!isValidServerJar(candidate, maxBytes))
      continue;

    if (bestTag.empty() || compareReleaseTags(tag, bestTag) > 0) {
      bestTag = tag;
      bestPath = candidate;
    }
  }

  return bestPath;
}

std::string ScrcpyServerDownloader::downloadLatest(const Options& options)
{
#ifndef HAVE_LIBCURL
  (void)options;
  throw std::runtime_error(
    "Automatic scrcpy-server download requires libcurl support");
#else
  initCurlGlobal();

  std::string baseUrl = stripTrailingSlashes(options.releasesBaseUrl);
  if (baseUrl.empty())
    throw std::invalid_argument("scrcpy releases base URL must not be empty");
  if (options.httpsOnly && baseUrl.compare(0, 8, "https://") != 0)
    throw std::invalid_argument(
      core::format("scrcpy releases URL '%s' must use https://", baseUrl.c_str()));

  std::string cacheDir = stripTrailingSlashes(
    options.cacheDir.empty() ? defaultCacheDir() : options.cacheDir);
  if (cacheDir.empty())
    throw std::runtime_error(
      "Cannot determine cache directory for scrcpy-server; "
      "set XDG_CACHE_HOME or HOME");

  std::string tag;
  try {
    tag = resolveLatestTag(baseUrl, options);
  } catch (const LookupError& e) {
    std::string cached = findLatestCached(cacheDir, options.maxServerBytes);
    if (!cached.empty()) {
      vlog.error("Failed to check latest scrcpy-server release (%s); "
                 "using cached %s",
                 e.what(), cached.c_str());
      return cached;
    }
    throw;
  }

  std::string assetName = std::string(kAssetPrefix) + tag;
  std::string finalPath = cacheDir + "/" + assetName;
  if (isValidServerJar(finalPath, options.maxServerBytes)) {
    vlog.info("Using cached scrcpy-server %s at %s",
              tag.c_str(), finalPath.c_str());
    return finalPath;
  }

#ifdef HAVE_NETTLE
  std::string sumsUrl = baseUrl + "/download/" + tag + "/SHA256SUMS.txt";
  std::string sumsBody = fetchMetadataText(sumsUrl, options);
  std::string expectedSha256 = parseSha256Sums(sumsBody, assetName);
  if (expectedSha256.empty())
    throw std::runtime_error(
      core::format("SHA256SUMS.txt from '%s' does not contain a valid checksum for '%s'",
                   sumsUrl.c_str(), assetName.c_str()));
#endif

  std::string assetUrl = baseUrl + "/download/" + tag + "/" + assetName;
  vlog.info("Downloading scrcpy-server %s from %s",
            tag.c_str(), assetUrl.c_str());

  ensureCacheDir(cacheDir);

  std::string tmpTemplate = cacheDir + "/." + assetName + ".tmp.XXXXXX";
  std::vector<char> tmpBuf(tmpTemplate.begin(), tmpTemplate.end());
  tmpBuf.push_back('\0');

  int fd = ::mkstemp(tmpBuf.data());
  if (fd < 0)
    throw core::posix_error(
      core::format("Failed to create temporary file in '%s'", cacheDir.c_str()),
      errno);

  std::string tmpPath(tmpBuf.data());
  TempFileGuard tmpGuard(tmpPath);
  FdGuard fdGuard(fd);

  int fdFlags = ::fcntl(fd, F_GETFD);
  if (fdFlags >= 0)
    ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);

  CurlGuard curl(curl_easy_init());
  if (curl.get() == nullptr)
    throw std::runtime_error("curl_easy_init() failed");

  char errBuf[CURL_ERROR_SIZE];
  configureEasyHandle(curl.get(), assetUrl, options, errBuf,
                      true, options.maxServerBytes);

  FileWriteContext ctx(fd, options.maxServerBytes);
  setCurlOpt(curl.get(), CURLOPT_WRITEFUNCTION, writeFileCallback);
  setCurlOpt(curl.get(), CURLOPT_WRITEDATA, static_cast<void*>(&ctx));

  CURLcode rc = curl_easy_perform(curl.get());
  if (ctx.failed)
    throw std::runtime_error(
      core::format("Failed to download '%s': %s",
                   assetUrl.c_str(), ctx.error.c_str()));
  if (rc != CURLE_OK)
    throw std::runtime_error(
      core::format("Failed to download '%s': %s",
                   assetUrl.c_str(), formatCurlError(rc, errBuf).c_str()));

  long httpCode = 0;
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &httpCode);
  if (httpCode != 200)
    throw std::runtime_error(
      core::format("HTTP %ld while downloading '%s'", httpCode, assetUrl.c_str()));

  if (ctx.totalBytes < kMinZipBytes || ctx.magicBytes < 4 ||
      ctx.magic[0] != 0x50 || ctx.magic[1] != 0x4b ||
      ctx.magic[2] != 0x03 || ctx.magic[3] != 0x04)
    throw std::runtime_error(
      core::format("Downloaded '%s' is not a valid scrcpy-server archive",
                   assetUrl.c_str()));

#ifdef HAVE_NETTLE
  uint8_t digest[SHA256_DIGEST_SIZE];
#if NETTLE_VERSION_MAJOR >= 4
  sha256_digest(&ctx.sha256, digest);
#else
  sha256_digest(&ctx.sha256, SHA256_DIGEST_SIZE, digest);
#endif
  std::string actualSha256 = core::binToHex(digest, SHA256_DIGEST_SIZE);
  if (actualSha256 != expectedSha256)
    throw std::runtime_error(
      core::format("SHA-256 mismatch for '%s': expected %s, got %s",
                   assetName.c_str(),
                   expectedSha256.c_str(),
                   actualSha256.c_str()));
#endif

  if (::fchmod(fdGuard.get(), 0644) != 0)
    throw core::posix_error(
      core::format("Failed to set permissions on '%s'", tmpPath.c_str()),
      errno);

  if (fdGuard.closeChecked() != 0)
    throw core::posix_error(
      core::format("Failed closing '%s'", tmpPath.c_str()),
      errno);

  if (::rename(tmpPath.c_str(), finalPath.c_str()) != 0)
    throw core::posix_error(
      core::format("Failed to move '%s' to '%s'",
                   tmpPath.c_str(), finalPath.c_str()),
      errno);

  tmpGuard.disarm();
  vlog.info("Downloaded scrcpy-server %s to %s",
            tag.c_str(), finalPath.c_str());
  return finalPath;
#endif
}
