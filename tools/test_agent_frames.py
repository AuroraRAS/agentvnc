"""Computer Use screenshot history and frame difference tests."""

import io
import json
import unittest
from unittest.mock import patch

from vnc_agent.frames import screen_update
from vnc_agent.interactions import InteractionsClient, screen_history

try:
    from PIL import Image
except ImportError:
    Image = None


class HistoryTests(unittest.TestCase):
    @patch("vnc_agent.interactions.urllib.request.urlopen")
    def test_local_history_without_server_id(self, urlopen):
        client = InteractionsClient("key", "model", [], "", local_screen_history=True)
        call = {"type": "function_call", "id": "a"}
        urlopen.return_value.__enter__.return_value.read.side_effect = [
            json.dumps({"steps": [call]}).encode(),
            b'{"id": "server-id"}',
        ]
        task = [{"type": "text", "text": "task"}]
        first = client.create(task)
        result = {"type": "function_result", "call_id": "a", "result": task}
        second = client.create([result], previous_interaction_id=first["id"])
        body = json.loads(urlopen.call_args[0][0].data)
        self.assertFalse(body["store"])
        self.assertNotIn("previous_interaction_id", body)
        self.assertEqual(body["input"], screen_history([], task) + [call, result])
        self.assertEqual(second["id"], "server-id")

    def test_replay(self):
        text = {"type": "text", "text": "task"}
        image = {"type": "image", "data": "initial"}
        first = screen_history([], [text, image])
        call = {"type": "function_call", "id": "a", "signature": "sig"}
        result = {"type": "function_result", "call_id": "a", "result": [
            text, {"type": "image", "data": "latest"}]}
        second = screen_history(first + [call], [result])
        self.assertEqual(second[0]["content"], [text])
        self.assertEqual(second[1:], [call, result])
        self.assertEqual(first[0]["content"], [text, image])
        third = screen_history(second, [{"type": "function_result", "result": [text]}])
        self.assertEqual(third[2], result)
        fourth = screen_history(third, [text, image])
        self.assertEqual(fourth[2]["result"], [text])
        self.assertEqual(fourth[-1]["content"], [text, image])


@unittest.skipIf(Image is None, "Pillow unavailable")
class FrameTests(unittest.TestCase):
    def png(self, size, point=None, color="black"):
        frame = Image.new("RGBA", size, color)
        if point:
            frame.putpixel(point, (255, 0, 0, 255))
        buf = io.BytesIO()
        frame.save(buf, "PNG")
        return buf.getvalue()

    def test_edge_change(self):
        size = (1920, 1080)
        crop, note = screen_update(self.png(size), self.png(size, (1919, 1079)))
        self.assertIn("x=1855, y=1015", note)
        self.assertIn("1920x1080", note)
        with Image.open(io.BytesIO(crop)) as frame:
            self.assertEqual(frame.size, (65, 65))
            self.assertEqual(frame.getpixel((64, 64)), (255, 0, 0))

    def test_full_frame_fallbacks(self):
        size = (1024, 768)
        before = self.png(size)
        for after in (before, self.png((800, 600)), self.png(size, color="white"), b"invalid"):
            self.assertEqual(screen_update(before, after), (after, None))
