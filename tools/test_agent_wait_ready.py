"""Unit tests for VncDesktopExecutor.wait_ready error handling and auth prompts."""

import os
import tempfile
import unittest
from unittest.mock import Mock, patch

from vnc_agent import executor as executor_mod
from vnc_agent.executor import VncDesktopExecutor


class WaitReadyTest(unittest.TestCase):
    def test_fails_fast_on_viewer_last_error(self):
        client = Mock()
        client.request.return_value = (
            {
                "ok": True,
                "connected": False,
                "ready": False,
                "auth_prompt_active": False,
                "last_error": "Authentication with 127.0.0.1 failed. Reason given by the server:\n\nNo compatible connection security method is available.",
            },
            b"",
        )
        ex = VncDesktopExecutor(client)
        with self.assertRaisesRegex(RuntimeError, "No compatible connection security method is available"):
            ex.wait_ready(timeout=15.0)
        self.assertEqual(client.request.call_count, 1)

    @patch.object(executor_mod.time, "sleep", return_value=None)
    @patch.object(executor_mod.time, "monotonic")
    def test_auth_prompt_active_extends_deadline_until_ready(self, mock_mono, _mock_sleep):
        mock_mono.side_effect = [0.0, 20.0, 40.0, 60.0]
        client = Mock()
        client.request.side_effect = [
            (
                {
                    "ok": True,
                    "connected": True,
                    "ready": False,
                    "auth_prompt_active": True,
                    "last_error": "",
                },
                b"",
            ),
            (
                {
                    "ok": True,
                    "connected": True,
                    "ready": False,
                    "auth_prompt_active": True,
                    "last_error": "",
                },
                b"",
            ),
            (
                {
                    "ok": True,
                    "connected": True,
                    "ready": True,
                    "auth_prompt_active": False,
                    "last_error": "",
                    "frame_seq": 1,
                    "width": 1024,
                    "height": 768,
                },
                b"",
            ),
        ]
        ex = VncDesktopExecutor(client)
        with patch("builtins.print") as mock_print:
            status = ex.wait_ready(timeout=15.0)
        self.assertTrue(status["ready"])
        self.assertEqual((ex.width, ex.height), (1024, 768))
        mock_print.assert_called_once()

    def test_eof_surfaces_viewer_log_error(self):
        with tempfile.TemporaryDirectory() as td:
            log_path = os.path.join(td, "vncviewer.log")
            with open(log_path, "w", encoding="utf-8") as f:
                f.write(
                    "\n"
                    "TigerVNC v1.16.80\n"
                    "Built on: 2026-12-23 00:00\n"
                    "Wed Dec 23 02:55:00 2026\n"
                    " CConnection: Server supports RFB protocol version 3.8\n"
                    " CConnection: Choosing security type Tight (16)\n"
                    " CConn:       No supported Tight authentication method\n"
                )
            proc = Mock()
            proc.poll.return_value = 1
            client = Mock()
            client.request.side_effect = EOFError("Socket closed")

            ex = VncDesktopExecutor(client)
            with self.assertRaises(RuntimeError) as ctx:
                ex.wait_ready(timeout=15.0, viewer_proc=proc, viewer_log_path=log_path)
            msg = str(ctx.exception)
            self.assertIn("code 1", msg)
            self.assertIn("No supported Tight authentication method", msg)
            self.assertIn(log_path, msg)

    @patch.object(executor_mod.time, "sleep", return_value=None)
    @patch.object(executor_mod.time, "monotonic")
    def test_normal_timeout_without_error_or_auth_prompt(self, mock_mono, _mock_sleep):
        mock_mono.side_effect = [0.0, 5.0, 16.0]
        client = Mock()
        client.request.return_value = (
            {
                "ok": True,
                "connected": False,
                "ready": False,
                "auth_prompt_active": False,
                "last_error": "",
            },
            b"",
        )
        ex = VncDesktopExecutor(client)
        with self.assertRaises(TimeoutError):
            ex.wait_ready(timeout=15.0)


if __name__ == "__main__":
    unittest.main()
