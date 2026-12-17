"""FTP bridge recovery between collaborative instructions."""

import argparse
import unittest
from unittest.mock import Mock, patch

from vnc_agent import runner


class FtpRecoveryTest(unittest.TestCase):
    def setUp(self):
        self.args = argparse.Namespace(ftp=True, ftp_url=None, ftp_timeout=1,
                                       ftp_username="", ftp_password="")
        self.executor = Mock(ftp_client=None)
        self.url = "ftp://127.0.0.1:2121"

    @patch.object(runner.time, "monotonic", side_effect=[0, 3, 4, 7, 8])
    @patch.object(runner, "VncFtpClient")
    def test_failed_start_and_retry_then_menu_restart(self, factory, clock):
        first, second, third = Mock(), Mock(), Mock()
        factory.side_effect = [first, second, third]
        first.probe.side_effect = second.probe.side_effect = TimeoutError("timeout")
        third.probe.return_value = {"supported": True}
        client = runner._probe_ftp_bridge(self.args, self.url)
        self.assertIsNone(client)
        first.close.assert_called_once()
        status = self.executor.get_status
        status.return_value = dict(ftp_running=True, ftp_url=self.url)
        url, client = runner._refresh_ftp_bridge(self.args, self.executor, self.url, client)
        self.assertIsNone(client)
        second.close.assert_called_once()
        status.return_value = dict(ftp_running=True, ftp_url="ftp://127.0.0.1:3121")
        url, client = runner._refresh_ftp_bridge(self.args, self.executor, url, client)
        self.assertEqual(factory.call_args.kwargs["port"], 3121)
        self.assertIs(self.executor.ftp_client, third)
        status.return_value = dict(ftp_running=False)
        self.assertEqual(runner._refresh_ftp_bridge(self.args, self.executor, url, client),
                         (None, None))
        third.close.assert_called_once()
        self.assertIsNone(self.executor.ftp_client)

    @patch.object(runner, "VncFtpClient")
    def test_unsupported_bridge(self, factory):
        factory.return_value.probe.return_value = {"supported": False}
        self.assertIsNone(runner._probe_ftp_bridge(self.args, self.url))
        factory.return_value.close.assert_called_once()


if __name__ == "__main__":
    unittest.main()
