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

#include "ScrcpyVideoDecoder.h"

#include <cstring>
#include <stdexcept>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

#include <rfb/PixelBuffer.h>

ScrcpyVideoDecoder::ScrcpyVideoDecoder(int width, int height)
  : width_(width), height_(height), codec_(nullptr, freeCodec),
    frame_(av_frame_alloc(), freeFrame), rgbFrame_(av_frame_alloc(), freeFrame),
    scaler_(nullptr)
{
  const AVCodec* h264 = avcodec_find_decoder(AV_CODEC_ID_H264);
  if (!h264)
    throw std::runtime_error("Could not find the H.264 decoder");

  codec_.reset(avcodec_alloc_context3(h264));
  if (!codec_ || !frame_ || !rgbFrame_)
    throw std::runtime_error("Could not allocate the H.264 decoder");

  if (avcodec_open2(codec_.get(), h264, nullptr) < 0)
    throw std::runtime_error("Could not open the H.264 decoder");
}

ScrcpyVideoDecoder::~ScrcpyVideoDecoder()
{
  sws_freeContext(scaler_);
}

void ScrcpyVideoDecoder::freeCodec(AVCodecContext* codec)
{
  avcodec_free_context(&codec);
}

void ScrcpyVideoDecoder::freeFrame(AVFrame* frame)
{
  av_frame_free(&frame);
}

const rfb::PixelBuffer* ScrcpyVideoDecoder::framebuffer() const
{
  return framebuffer_.get();
}

bool ScrcpyVideoDecoder::decode(const uint8_t* data, size_t len,
                               const std::vector<uint8_t>& config)
{
  size_t size = config.size() + len;
  packetData_.resize(size + AV_INPUT_BUFFER_PADDING_SIZE);
  if (!config.empty())
    std::memcpy(packetData_.data(), config.data(), config.size());
  std::memcpy(packetData_.data() + config.size(), data, len);
  std::memset(packetData_.data() + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);

  AVPacket packet = {};
  packet.data = packetData_.data();
  packet.size = static_cast<int>(size);
  packet.pts = packet.dts = AV_NOPTS_VALUE;

  bool decoded = false;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(57, 37, 0)
  if (avcodec_send_packet(codec_.get(), &packet) < 0)
    return false;

  while (avcodec_receive_frame(codec_.get(), frame_.get()) == 0) {
#else
  int gotFrame = 0;
  if (avcodec_decode_video2(codec_.get(), frame_.get(), &gotFrame, &packet) >= 0 &&
      gotFrame) {
#endif
    // Discard any output that disagrees with the current scrcpy dimensions.
    if (frame_->width == width_ && frame_->height == height_) {
      convertFrame();
      decoded = true;
    }
  }
  return decoded;
}

void ScrcpyVideoDecoder::convertFrame()
{
  scaler_ = sws_getCachedContext(scaler_, width_, height_,
                                 static_cast<AVPixelFormat>(frame_->format),
                                 width_, height_, AV_PIX_FMT_BGR0, SWS_POINT,
                                 nullptr, nullptr, nullptr);
  if (!scaler_)
    throw std::runtime_error("Could not allocate the H.264 colour converter");

  const int* coefficients = sws_getCoefficients(frame_->colorspace);
  sws_setColorspaceDetails(scaler_, coefficients,
                           frame_->color_range == AVCOL_RANGE_JPEG,
                           coefficients, 1, 0, 1 << 16, 1 << 16);

  if (!framebuffer_) {
    rgbFrame_->format = AV_PIX_FMT_BGR0;
    rgbFrame_->width = width_;
    rgbFrame_->height = height_;
    if (av_frame_get_buffer(rgbFrame_.get(), 0) < 0)
      throw std::runtime_error("Could not allocate the decoded framebuffer");
  }

  if (sws_scale(scaler_, frame_->data, frame_->linesize, 0, height_,
                rgbFrame_->data, rgbFrame_->linesize) != height_)
    throw std::runtime_error("Could not convert the decoded H.264 frame");

  if (!framebuffer_) {
    const rfb::PixelFormat format(32, 24, false, true, 255, 255, 255, 16, 8, 0);
    framebuffer_.reset(new rfb::FullFramePixelBuffer(
      format, width_, height_, rgbFrame_->data[0], rgbFrame_->linesize[0] / 4));
  }
}
