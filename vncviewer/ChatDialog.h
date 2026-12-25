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

#ifndef __CHATDIALOG_H__
#define __CHATDIALOG_H__

#include <string>

#include <FL/Fl_Double_Window.H>
#include <FL/Fl_Text_Buffer.H>

class CConn;
class Fl_Box;
class Fl_Button;
class Fl_Input;
class Fl_Text_Display;

class ChatDialog : public Fl_Double_Window {
public:
  explicit ChatDialog(CConn* cc);
  ~ChatDialog();

  void show() override;
  void append(bool local, const std::string& text);
  void updateControls();

private:
  static void handleSend(Fl_Widget*, void* data);
  static void handleClose(Fl_Widget*, void* data);

  CConn* cc;
  Fl_Text_Buffer history;
  Fl_Text_Display* transcript;
  Fl_Box* status;
  Fl_Input* input;
  Fl_Button* send;
};

#endif
