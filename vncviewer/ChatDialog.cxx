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

#include <stdexcept>

#include <FL/Fl_Input.H>
#include <FL/Fl_Return_Button.H>
#include <FL/Fl_Text_Display.H>

#include <core/i18n.h>
#include <core/string.h>

#include "fltk/layout.h"
#include "CConn.h"
#include "ChatDialog.h"
#include "parameters.h"
#include "vncviewer.h"

ChatDialog::ChatDialog(CConn* cc_)
  : Fl_Double_Window(480, 340), cc(cc_)
{
  copy_label(core::format(_("VNC notes - %s"), cc->getServerName()).c_str());
  const int width = w() - 2 * OUTER_MARGIN;
  const int row = h() - OUTER_MARGIN - BUTTON_HEIGHT;

  status = fltk_box(OUTER_MARGIN, OUTER_MARGIN, width, INPUT_HEIGHT);
  status->align(FL_ALIGN_INSIDE | FL_ALIGN_LEFT | FL_ALIGN_CLIP);

  int top = status->y() + status->h() + TIGHT_MARGIN;
  transcript = new Fl_Text_Display(OUTER_MARGIN, top, width,
                                   row - INNER_MARGIN - top);
  transcript->buffer(history);
  transcript->textfont(FL_HELVETICA);
  transcript->textsize(FL_NORMAL_SIZE);
  transcript->wrap_mode(Fl_Text_Display::WRAP_AT_BOUNDS, 0);

  input = new Fl_Input(OUTER_MARGIN, row, width - INNER_MARGIN - BUTTON_WIDTH,
                       BUTTON_HEIGHT);
  input->when(FL_WHEN_ENTER_KEY_ALWAYS);
  input->callback(handleSend, this);
  send = new Fl_Return_Button(w() - OUTER_MARGIN - BUTTON_WIDTH, row,
                              BUTTON_WIDTH, BUTTON_HEIGHT, _("&Send"));
  send->callback(handleSend, this);

  end();
  resizable(transcript);
  size_range(400, 200);
  set_non_modal();
  callback(handleClose, this);
}

ChatDialog::~ChatDialog()
{
  transcript->buffer(nullptr);
}

void ChatDialog::show()
{
  try {
    cc->openChat();
    cc->flushOutput();
  } catch (std::exception& e) {
    abort_connection_unexpected(cc->getServerName(), e);
    return;
  }
  updateControls();
  Fl_Double_Window::show();
  input->take_focus();
  transcript->show_insert_position();
}

void ChatDialog::updateControls()
{
  if (cc->chatAvailable() && !viewOnly) {
    input->activate();
    send->activate();
    status->label(cc->legacyRealVNCChat() ?
                  _("Replies appear on the shared desktop.") :
                  _("Press Enter to send a note."));
  } else {
    input->deactivate();
    send->deactivate();
    status->label(viewOnly ? _("View only. Sending notes is disabled.") :
                             _("The server has disabled notes."));
  }
}

void ChatDialog::append(bool local, const std::string& text)
{
  std::string entry = local ? _("You") : _("Remote");
  entry += "\n    ";
  for (char c : text) {
    entry += c;
    if (c == '\n')
      entry += "    ";
  }
  entry += "\n\n";
  history.append(entry.c_str());

  // Keep a bounded, in-memory transcript for this connection only.
  const int limit = 128 * 1024;
  if (history.length() > limit) {
    int start = history.utf8_align(history.length() - limit);
    history.remove(0, history.line_end(start) + 1);
  }
  transcript->insert_position(history.length());
  if (shown())
    transcript->show_insert_position();
}

void ChatDialog::handleSend(Fl_Widget*, void* data)
{
  ChatDialog* self = (ChatDialog*)data;
  std::string text = self->input->value();
  if (text.empty() || viewOnly || !self->cc->chatAvailable())
    return;

  try {
    self->cc->sendChat(text);
    self->cc->flushOutput();
  } catch (std::invalid_argument& e) {
    self->status->copy_label(e.what());
    self->input->take_focus();
    return;
  } catch (std::exception& e) {
    abort_connection_unexpected(self->cc->getServerName(), e);
    return;
  }
  self->append(true, text);
  self->input->value("");
  self->updateControls();
  self->input->take_focus();
}

void ChatDialog::handleClose(Fl_Widget*, void* data)
{
  ChatDialog* self = (ChatDialog*)data;
  self->hide();
  try {
    self->cc->closeChat();
    self->cc->flushOutput();
  } catch (std::exception& e) {
    abort_connection_unexpected(self->cc->getServerName(), e);
  }
}
