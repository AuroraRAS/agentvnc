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

#ifndef __SCRCPYVNCSERVER_SCRCPYSERVERDOWNLOADER_H__
#define __SCRCPYVNCSERVER_SCRCPYSERVERDOWNLOADER_H__

#include <stddef.h>
#include <string>

class ScrcpyServerDownloader {
public:
  static const char* const kDefaultReleasesBaseUrl;
  static const size_t kDefaultMaxServerBytes = 16 * 1024 * 1024;
  static const size_t kMaxMetadataBytes = 64 * 1024;

  struct Options {
    Options()
      : releasesBaseUrl(kDefaultReleasesBaseUrl),
        httpsOnly(true),
        connectTimeoutSec(15),
        timeoutSec(60),
        maxServerBytes(kDefaultMaxServerBytes)
    {}

    std::string releasesBaseUrl;
    std::string cacheDir;
    bool httpsOnly;
    long connectTimeoutSec;
    long timeoutSec;
    size_t maxServerBytes;
  };

  static std::string downloadLatest(const Options& options = Options());
  static std::string defaultCacheDir();

  static bool isValidReleaseTag(const std::string& tag);
  static std::string parseReleaseTagFromLocation(const std::string& location,
                                                 const std::string& releasesBaseUrl);
  static int compareReleaseTags(const std::string& a, const std::string& b);
  static std::string parseSha256Sums(const std::string& content,
                                     const std::string& assetName);
  static bool isValidServerJar(const std::string& path,
                               size_t maxBytes = kDefaultMaxServerBytes);
  static std::string findLatestCached(const std::string& cacheDir,
                                      size_t maxBytes = kDefaultMaxServerBytes);
};

#endif // __SCRCPYVNCSERVER_SCRCPYSERVERDOWNLOADER_H__
