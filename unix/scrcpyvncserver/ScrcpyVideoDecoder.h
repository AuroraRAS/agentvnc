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

#ifndef __SCRCPYVNCSERVER_SCRCPYVIDEODECODER_H__
#define __SCRCPYVNCSERVER_SCRCPYVIDEODECODER_H__

#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct SwsContext;

namespace rfb {
  class FullFramePixelBuffer;
  class PixelBuffer;
}

class ScrcpyVideoDecoder {
public:
  ScrcpyVideoDecoder(int width, int height);
  ~ScrcpyVideoDecoder();

  // scrcpy supplies complete H.264 access units. Prepend the codec config
  // when starting from a keyframe without inline parameter sets.
  bool decode(const uint8_t* data, size_t len,
              const std::vector<uint8_t>& config);
  const rfb::PixelBuffer* framebuffer() const;

private:
  void convertFrame();

  static void freeCodec(AVCodecContext* codec);
  static void freeFrame(AVFrame* frame);

  const int width_;
  const int height_;
  std::unique_ptr<AVCodecContext, decltype(&freeCodec)> codec_;
  std::unique_ptr<AVFrame, decltype(&freeFrame)> frame_;
  std::unique_ptr<AVFrame, decltype(&freeFrame)> rgbFrame_;
  SwsContext* scaler_;
  std::unique_ptr<rfb::FullFramePixelBuffer> framebuffer_;
  std::vector<uint8_t> packetData_;
};

#endif // __SCRCPYVNCSERVER_SCRCPYVIDEODECODER_H__
