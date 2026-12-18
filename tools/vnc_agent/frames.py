"""Screen updates for the Computer Use Interactions client."""

import io
from typing import Optional, Tuple


def screen_update(previous: Optional[bytes], current: bytes) -> Tuple[bytes, Optional[str]]:
    """Return a native-resolution crop only when it saves 768px tiles."""
    if not previous or previous == current:
        return current, None
    try:
        from PIL import Image, ImageChops

        with Image.open(io.BytesIO(previous)) as before, Image.open(io.BytesIO(current)) as after:
            if before.size != after.size:
                return current, None
            width, height = after.size
            if width <= 768 and height <= 768:
                return current, None
            rgb = after.convert("RGB")
            box = ImageChops.difference(before.convert("RGB"), rgb).getbbox()
            if not box:
                return current, None
            # Leave context around small changes such as a caret or menu item.
            left, top, right, bottom = box
            x, y = max(0, left - 64), max(0, top - 64)
            right, bottom = min(width, right + 64), min(height, bottom + 64)
            w, h = right - x, bottom - y
            if w * h > width * height // 4:
                return current, None

            def tiles(a: int, b: int) -> int:
                return ((a + 767) // 768) * ((b + 767) // 768)

            if tiles(w, h) >= tiles(width, height):
                return current, None
            out = io.BytesIO()
            rgb.crop((x, y, right, bottom)).save(out, format="PNG")
            return out.getvalue(), (
                f"Screen crop {w}x{h} px at top-left offset (x={x}, y={y}) on "
                f"{width}x{height} px screen. Add the offset to crop pixels before "
                "normalizing actions to 0..1000 on the full screen. "
                "Use take_screenshot for the full screen."
            )
    except (ImportError, OSError, ValueError):
        return current, None
