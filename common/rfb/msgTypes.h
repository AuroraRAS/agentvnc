/* Copyright (C) 2002-2005 RealVNC Ltd.  All Rights Reserved.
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
#ifndef __RFB_MSGTYPES_H__
#define __RFB_MSGTYPES_H__

namespace rfb {
  // RealVNC RFB 4.1 uses framed messages with 16-bit types.
  const int rfb4UpdateStart = 4;
  const int rfb4UpdateEnd = 5;
  const int rfb4Init = 16;
  const int rfb4EnableExtension = 17;
  const int rfb4Extension = 18;
  const int rfb4Sync = 20;
  const int rfb4Rectangle = 0x8000;

  // server to client

  const int msgTypeFramebufferUpdate = 0;
  const int msgTypeSetColourMapEntries = 1;
  const int msgTypeBell = 2;
  const int msgTypeServerCutText = 3;
  const int msgTypeFileTransfer = 7;
  const int msgTypeTextChat = 11; // bidirectional
  const int msgTypeServerState = 173;

  const int msgTypeTightFileListData = 130;
  const int msgTypeTightFileDownloadData = 131;
  const int msgTypeTightFileUploadCancel = 132;
  const int msgTypeTightFileDownloadFailed = 133;

  const int msgTypeEndOfContinuousUpdates = 150;

  const int msgTypeServerFence = 248;

  const int msgTypeTightExt = 252;

  const int msgTypeGIIServerMessage = 253;

  // client to server

  const int msgTypeSetPixelFormat = 0;
  const int msgTypeFixColourMapEntries = 1;
  const int msgTypeSetEncodings = 2;
  const int msgTypeFramebufferUpdateRequest = 3;
  const int msgTypeKeyEvent = 4;
  const int msgTypePointerEvent = 5;
  const int msgTypeClientCutText = 6;

  const int msgTypeTightFileListRequest = 130;
  const int msgTypeTightFileDownloadRequest = 131;
  const int msgTypeTightFileUploadRequest = 132;
  const int msgTypeTightFileUploadData = 133;
  const int msgTypeTightFileDownloadCancel = 134;
  const int msgTypeTightFileUploadFailed = 135;
  const int msgTypeTightFileCreateDirRequest = 136;

  const int msgTypeEnableContinuousUpdates = 150;

  const int msgTypeClientFence = 248;

  const int msgTypeSetDesktopSize = 251;

  const int msgTypeGIIClientMessage = 253;

  const int msgTypeQEMUClientMessage = 255;

  const int msgTypeQEMUServerMessage = 255;
}
#endif
