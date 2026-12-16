"""System One REST client (TypeSafe System One & Gemini Decisions), frame metrics, and image/BBox helpers."""

from dataclasses import dataclass
import base64
import io
import json
import math
import os
import re
import shutil
import ssl
import struct
import subprocess
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
import zlib
from typing import Any, Dict, List, Optional, Sequence, Tuple

from .constants import (
    DEFAULT_GEMINI_DECISION_MODEL,
    DEFAULT_SYSTEM_ONE_MODEL,
    GEMINI_DECISIONS_URL,
    REPO_ROOT,
    SYSTEM_ONE_IMAGE_RESOLUTIONS,
    SYSTEM_ONE_PROVIDERS,
    TYPESAFE_SYSTEM_ONE_URL,
)

try:
    import numpy as np  # type: ignore
except ImportError:  # pragma: no cover
    np = None  # type: ignore

try:
    from PIL import Image, ImageDraw  # type: ignore
except ImportError:  # pragma: no cover
    Image = None  # type: ignore
    ImageDraw = None  # type: ignore

try:
    from scipy.ndimage import uniform_filter  # type: ignore
except ImportError:  # pragma: no cover
    uniform_filter = None  # type: ignore


TYPESAFE_API_BASE = "https://api.typesafe.ai"
TYPESAFE_IMAGES_HEADER = "TypeSafe-Danger-Zone-Images"

GEMINI_DECISION_MODEL_PREFIX = "gemini-decision"
GEMINI_DECISION_QUESTION_TYPES = frozenset({"noul", "choice", "score"})
GEMINI_DECISION_MAX_QUESTIONS = 1000
_GEMINI_QUESTION_KEY_RE = re.compile(r"^[A-Za-z0-9_-]{1,64}$")
_GEMINI_IMAGE_MIME_BY_FMT: Dict[str, str] = {
    "png": "image/png",
    "jpg": "image/jpeg",
    "jpeg": "image/jpeg",
    "webp": "image/webp",
    "heic": "image/heic",
    "heif": "image/heif",
    "gif": "image/gif",
    "bmp": "image/bmp",
    "tif": "image/tiff",
    "tiff": "image/tiff",
}

TYPESAFE_MIN_IMAGE_DIM = 280
TYPESAFE_MAX_IMAGE_DIM = 1568
TYPESAFE_MIN_IMAGE_PIXELS = 78400
TYPESAFE_MAX_IMAGE_PIXELS = 2458624
TYPESAFE_PNG_JPEG_FALLBACK_BYTES = 8 * 1024 * 1024


def _encode_rgb_png(width: int, height: int, rgb_bytes: bytes) -> bytes:
    """Encode raw RGB24 bytes into a PNG byte buffer."""
    if Image is not None:
        buf = io.BytesIO()
        img = Image.frombytes("RGB", (width, height), rgb_bytes)
        img.save(buf, format="PNG")
        return buf.getvalue()

    def _chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack("!I", len(data)) + tag + data + struct.pack("!I", crc)

    ihdr = struct.pack("!IIBBBBB", width, height, 8, 2, 0, 0, 0)
    stride = width * 3
    raw_rows = bytearray()
    for y in range(height):
        raw_rows.append(0)
        start = y * stride
        raw_rows.extend(rgb_bytes[start : start + stride])
    idat = zlib.compress(bytes(raw_rows), level=6)
    return b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", idat) + _chunk(b"IEND", b"")


def load_typesafe_api_key(key_file: Optional[str] = None) -> str:
    """Load TypeSafe API key from ``key_file`` (default ``typesafe.key``) or ``TYPESAFE_API_KEY``."""
    resolved = key_file if key_file is not None else os.path.join(REPO_ROOT, "typesafe.key")
    env_key = os.environ.get("TYPESAFE_API_KEY", "").strip()
    if env_key and not key_file:
        return env_key
    if resolved and os.path.exists(resolved):
        with open(resolved, "r", encoding="utf-8") as f:
            key = f.read().strip()
        if key:
            return key
    if env_key:
        return env_key
    raise FileNotFoundError(f"TypeSafe API key not found at {resolved!r} or TYPESAFE_API_KEY")


def try_load_typesafe_api_key(key_file: Optional[str] = None) -> Optional[str]:
    """Return TypeSafe API key if available, otherwise ``None``."""
    try:
        return load_typesafe_api_key(key_file)
    except (FileNotFoundError, OSError):
        return None


def resolve_system_one_config(
    provider: Optional[str] = None,
    model: Optional[str] = None,
    base_url: Optional[str] = None,
) -> Tuple[str, str, str]:
    """Resolve ``(provider, model, base_url)`` across TypeSafe System One and Gemini Decisions."""
    raw_provider = str(provider or "auto").strip().lower()
    if raw_provider not in SYSTEM_ONE_PROVIDERS:
        raise ValueError(
            f"Unsupported System One provider {provider!r}; expected one of {list(SYSTEM_ONE_PROVIDERS)}"
        )

    raw_model = str(model).strip() if model is not None and str(model).strip() else None
    raw_url = str(base_url).strip() if base_url is not None and str(base_url).strip() else None

    if raw_provider == "auto":
        inferred_gemini = False
        if raw_model and raw_model.lower().startswith(GEMINI_DECISION_MODEL_PREFIX):
            inferred_gemini = True
        elif raw_url:
            parsed_url = urllib.parse.urlsplit(raw_url)
            host = (parsed_url.hostname or "").lower()
            path = parsed_url.path.rstrip("/")
            if host == "generativelanguage.googleapis.com" or path.endswith("/decisions"):
                inferred_gemini = True
        resolved_provider = "gemini" if inferred_gemini else "typesafe"
    else:
        resolved_provider = raw_provider

    if resolved_provider == "gemini":
        return (
            "gemini",
            raw_model or DEFAULT_GEMINI_DECISION_MODEL,
            raw_url or GEMINI_DECISIONS_URL,
        )
    return (
        "typesafe",
        raw_model or DEFAULT_SYSTEM_ONE_MODEL,
        raw_url or TYPESAFE_SYSTEM_ONE_URL,
    )


class SystemOneApiError(RuntimeError):
    """Structured error from the System One REST API (TypeSafe or Gemini Decisions)."""

    def __init__(self, status_code: Optional[int], raw_body: str, provider: str = "typesafe") -> None:
        self.status_code = status_code
        self.raw_body = raw_body or ""
        self.provider = provider
        self.error_type = ""
        self.error_message = self.raw_body.strip()

        try:
            parsed = json.loads(self.raw_body)
        except (json.JSONDecodeError, TypeError):
            parsed = None

        if isinstance(parsed, dict):
            err_obj = parsed.get("error")
            if isinstance(err_obj, dict):
                msg = err_obj.get("message")
                etype = err_obj.get("status")
                if not (isinstance(etype, str) and etype.strip()):
                    code = err_obj.get("code")
                    etype = str(code) if isinstance(code, (str, int)) else ""
                if isinstance(msg, str) and msg.strip():
                    self.error_message = msg.strip()
                if isinstance(etype, str) and etype.strip():
                    self.error_type = etype.strip()
            else:
                detail = parsed.get("detail")
                if isinstance(detail, dict):
                    msg = detail.get("message")
                    etype = detail.get("error_type") or detail.get("code")
                    if isinstance(msg, str) and msg.strip():
                        self.error_message = msg.strip()
                    if isinstance(etype, str) and etype.strip():
                        self.error_type = etype.strip()
                elif isinstance(detail, list) and detail:
                    parts: List[str] = []
                    for item in detail:
                        if isinstance(item, dict):
                            loc = ".".join(str(x) for x in item.get("loc", []) if x is not None)
                            msg = str(item.get("msg", "")).strip()
                            parts.append(f"{loc}: {msg}" if loc and msg else (msg or json.dumps(item)))
                        else:
                            parts.append(str(item))
                    if parts:
                        self.error_message = "; ".join(parts)
                        self.error_type = "validation_error"
                elif isinstance(detail, str) and detail.strip():
                    self.error_message = detail.strip()
                elif isinstance(parsed.get("message"), str) and parsed["message"].strip():
                    self.error_message = parsed["message"].strip()

        label = "Gemini Decisions API" if provider == "gemini" else "TypeSafe System One"
        if status_code is not None:
            summary = f"{label} HTTP {status_code}: {self.error_message or self.error_type or 'Unknown error'}"
        else:
            summary = f"{label} error: {self.error_message or 'Unknown error'}"
        super().__init__(summary)

    @property
    def is_auth_error(self) -> bool:
        return self.status_code in (401, 403)

    @property
    def is_retryable(self) -> bool:
        return self.status_code in (429, 500, 502, 503, 504) or self.status_code is None


@dataclass
class FrameSnapshot:
    """In-memory RGB24 desktop frame snapshot."""

    width: int
    height: int
    rgb_bytes: bytes
    frame_seq: int = 0
    timestamp: float = 0.0
    png_bytes: Optional[bytes] = None

    def to_png_bytes(self) -> bytes:
        if self.png_bytes is None:
            self.png_bytes = _encode_rgb_png(self.width, self.height, self.rgb_bytes)
        return self.png_bytes


def validate_bbox(bbox: Any, name: str = "roi") -> List[int]:
    """Validate and normalize ``BBox`` ``[ymin, xmin, ymax, xmax]`` in ``0..1000``."""
    if not isinstance(bbox, (list, tuple)) or len(bbox) != 4:
        raise ValueError(f"{name} must be a 4-element [ymin, xmin, ymax, xmax] list, got {bbox!r}")
    coords: List[int] = []
    for idx, raw in enumerate(bbox):
        if isinstance(raw, bool) or not isinstance(raw, (int, float)) or not math.isfinite(float(raw)):
            raise ValueError(f"{name}[{idx}] must be a finite number in 0..1000, got {raw!r}")
        coords.append(int(round(float(raw))))
    ymin, xmin, ymax, xmax = coords
    if ymin < 0 or xmin < 0 or ymax > 1000 or xmax > 1000:
        raise ValueError(f"{name} coordinates must lie within 0..1000, got {coords!r}")
    if ymin >= ymax or xmin >= xmax:
        raise ValueError(f"{name} must satisfy ymin < ymax and xmin < xmax, got {coords!r}")
    return [ymin, xmin, ymax, xmax]


def bbox_to_pixels(bbox: Sequence[int], width: int, height: int) -> Tuple[int, int, int, int]:
    """Convert normalized ``[ymin, xmin, ymax, xmax]`` (0..1000) to ``(x0, y0, x1, y1)`` pixels."""
    if width <= 0 or height <= 0:
        raise ValueError(f"Invalid frame dimensions: {width}x{height}")
    ymin, xmin, ymax, xmax = [int(v) for v in bbox]
    x0 = max(0, min(width - 1, int(math.floor((xmin / 1000.0) * width))))
    y0 = max(0, min(height - 1, int(math.floor((ymin / 1000.0) * height))))
    x1 = max(x0 + 1, min(width, int(math.ceil((xmax / 1000.0) * width))))
    y1 = max(y0 + 1, min(height, int(math.ceil((ymax / 1000.0) * height))))
    return x0, y0, x1, y1


def pad_bbox_norm(bbox: Sequence[int], amount: float, mode: str = "pad") -> List[int]:
    """Expand a normalized ``BBox`` around its center, clamped to ``0..1000``.

    - ``mode='scale'``: multiply width and height by ``amount`` (e.g. ``1.5`` for 1.5x ROI).
    - ``mode='pad'``: add ``amount * span`` padding on each side (e.g. ``0.20`` for 20% pad).
    """
    ymin, xmin, ymax, xmax = validate_bbox(list(bbox), name="bbox")
    h = ymax - ymin
    w = xmax - xmin
    cy = (ymin + ymax) / 2.0
    cx = (xmin + xmax) / 2.0
    if mode == "scale":
        new_h = max(1.0, h * float(amount))
        new_w = max(1.0, w * float(amount))
    elif mode == "pad":
        new_h = max(1.0, h * (1.0 + 2.0 * float(amount)))
        new_w = max(1.0, w * (1.0 + 2.0 * float(amount)))
    else:
        raise ValueError(f"Unsupported pad mode: {mode!r}")

    ny0 = max(0, int(round(cy - new_h / 2.0)))
    nx0 = max(0, int(round(cx - new_w / 2.0)))
    ny1 = min(1000, int(round(cy + new_h / 2.0)))
    nx1 = min(1000, int(round(cx + new_w / 2.0)))
    if ny1 <= ny0:
        ny1 = min(1000, ny0 + 1)
        ny0 = max(0, ny1 - 1)
    if nx1 <= nx0:
        nx1 = min(1000, nx0 + 1)
        nx0 = max(0, nx1 - 1)
    return [ny0, nx0, ny1, nx1]


@dataclass
class PreparedImage:
    """Image prepared within TypeSafe's 280..1568px constraints with inverse coordinate mapping."""

    image_bytes: bytes
    image_format: str
    orig_width: int
    orig_height: int
    out_width: int
    out_height: int
    pad_x: int
    pad_y: int
    content_width: int
    content_height: int
    crop_bbox_norm: List[int]

    def map_box_to_screen_bbox(self, box_edges: Dict[str, Any]) -> List[int]:
        """Map TypeSafe ``BoxAnswer.box`` (0..1 edges) back to full-screen ``[ymin, xmin, ymax, xmax]`` (0..1000)."""
        top = float(box_edges["top"])
        bottom = float(box_edges["bottom"])
        left = float(box_edges["left"])
        right = float(box_edges["right"])
        if not (0 <= top < bottom <= 1 and 0 <= left < right <= 1):
            raise ValueError("System One box edges must be ordered within 0..1")

        px_left = left * self.out_width
        px_right = right * self.out_width
        px_top = top * self.out_height
        px_bottom = bottom * self.out_height

        rel_left = max(0.0, min(1.0, (px_left - self.pad_x) / max(1.0, float(self.content_width))))
        rel_right = max(0.0, min(1.0, (px_right - self.pad_x) / max(1.0, float(self.content_width))))
        rel_top = max(0.0, min(1.0, (px_top - self.pad_y) / max(1.0, float(self.content_height))))
        rel_bottom = max(0.0, min(1.0, (px_bottom - self.pad_y) / max(1.0, float(self.content_height))))

        if rel_right <= rel_left or rel_bottom <= rel_top:
            raise ValueError("System One box is outside the image content")

        cy0, cx0, cy1, cx1 = self.crop_bbox_norm
        span_y = cy1 - cy0
        span_x = cx1 - cx0

        sy0 = max(0, min(999, int(round(cy0 + rel_top * span_y))))
        sx0 = max(0, min(999, int(round(cx0 + rel_left * span_x))))
        sy1 = max(sy0 + 1, min(1000, int(round(cy0 + rel_bottom * span_y))))
        sx1 = max(sx0 + 1, min(1000, int(round(cx0 + rel_right * span_x))))
        return [sy0, sx0, sy1, sx1]


def _crop_rgb_fallback(
    frame: FrameSnapshot, x0: int, y0: int, x1: int, y1: int
) -> Tuple[int, int, bytes]:
    cw = x1 - x0
    ch = y1 - y0
    stride = frame.width * 3
    row_start = x0 * 3
    row_end = x1 * 3
    out = bytearray()
    for y in range(y0, y1):
        base = y * stride
        out.extend(frame.rgb_bytes[base + row_start : base + row_end])
    return cw, ch, bytes(out)


def prepare_image_for_system_one(
    frame: FrameSnapshot,
    crop_bbox_norm: Optional[Sequence[int]] = None,
) -> PreparedImage:
    """Crop ``frame`` to ``crop_bbox_norm`` and resize/pad into TypeSafe's 280..1568 px bounds."""
    crop_norm = (
        validate_bbox(list(crop_bbox_norm), name="crop_bbox")
        if crop_bbox_norm is not None
        else [0, 0, 1000, 1000]
    )
    x0, y0, x1, y1 = bbox_to_pixels(crop_norm, frame.width, frame.height)
    orig_w = x1 - x0
    orig_h = y1 - y0

    max_side = max(orig_w, orig_h)
    min_side = min(orig_w, orig_h)
    scale = 1.0
    if max_side > TYPESAFE_MAX_IMAGE_DIM:
        scale = TYPESAFE_MAX_IMAGE_DIM / float(max_side)
    elif min_side < TYPESAFE_MIN_IMAGE_DIM:
        desired_up = max(2.0, min(3.0, 140.0 / float(min_side)))
        scale = min(
            desired_up,
            TYPESAFE_MIN_IMAGE_DIM / float(min_side),
            TYPESAFE_MAX_IMAGE_DIM / float(max_side),
        )

    content_w = max(1, min(TYPESAFE_MAX_IMAGE_DIM, int(round(orig_w * scale))))
    content_h = max(1, min(TYPESAFE_MAX_IMAGE_DIM, int(round(orig_h * scale))))

    out_w = max(TYPESAFE_MIN_IMAGE_DIM, content_w)
    out_h = max(TYPESAFE_MIN_IMAGE_DIM, content_h)
    pad_x = (out_w - content_w) // 2
    pad_y = (out_h - content_h) // 2

    if Image is not None:
        full_img = Image.frombytes("RGB", (frame.width, frame.height), frame.rgb_bytes)
        cropped = full_img.crop((x0, y0, x1, y1))
        if (content_w, content_h) != (orig_w, orig_h):
            resample = Image.Resampling.BILINEAR if hasattr(Image, "Resampling") else Image.BILINEAR
            cropped = cropped.resize((content_w, content_h), resample=resample)
        if (out_w, out_h) != (content_w, content_h):
            canvas = Image.new("RGB", (out_w, out_h), (128, 128, 128))
            canvas.paste(cropped, (pad_x, pad_y))
            final_img = canvas
        else:
            final_img = cropped

        buf = io.BytesIO()
        final_img.save(buf, format="PNG")
        img_bytes = buf.getvalue()
        img_fmt = "png"
        if len(img_bytes) > TYPESAFE_PNG_JPEG_FALLBACK_BYTES:
            jbuf = io.BytesIO()
            final_img.convert("RGB").save(jbuf, format="JPEG", quality=90)
            img_bytes = jbuf.getvalue()
            img_fmt = "jpeg"
    else:  # pragma: no cover
        cw, ch, cropped_rgb = _crop_rgb_fallback(frame, x0, y0, x1, y1)
        if np is not None:
            arr = np.frombuffer(cropped_rgb, dtype=np.uint8).reshape((ch, cw, 3))
            if (content_w, content_h) != (cw, ch):
                ys = np.clip((np.arange(content_h) * ch / content_h).astype(np.int64), 0, ch - 1)
                xs = np.clip((np.arange(content_w) * cw / content_w).astype(np.int64), 0, cw - 1)
                arr = arr[np.ix_(ys, xs)]
            if (out_w, out_h) != (content_w, content_h):
                canvas = np.full((out_h, out_w, 3), 128, dtype=np.uint8)
                canvas[pad_y : pad_y + content_h, pad_x : pad_x + content_w] = arr
                arr = canvas
            img_bytes = _encode_rgb_png(out_w, out_h, arr.tobytes())
        else:
            pad_l = b"\x80\x80\x80" * pad_x
            pad_r = b"\x80\x80\x80" * (out_w - content_w - pad_x)
            blank_row = b"\x80\x80\x80" * out_w
            rows = [blank_row] * pad_y
            columns = [3 * (x * cw // content_w) for x in range(content_w)]
            stride = cw * 3
            for y in range(content_h):
                offset = (y * ch // content_h) * stride
                source = cropped_rgb[offset : offset + stride]
                row = source if cw == content_w else b"".join(source[x : x + 3] for x in columns)
                rows.append(pad_l + row + pad_r)
            rows.extend([blank_row] * (out_h - content_h - pad_y))
            img_bytes = _encode_rgb_png(out_w, out_h, b"".join(rows))
        img_fmt = "png"

    return PreparedImage(
        image_bytes=img_bytes,
        image_format=img_fmt,
        orig_width=orig_w,
        orig_height=orig_h,
        out_width=out_w,
        out_height=out_h,
        pad_x=pad_x,
        pad_y=pad_y,
        content_width=content_w,
        content_height=content_h,
        crop_bbox_norm=crop_norm,
    )


def render_annotated_crop_png(
    frame: FrameSnapshot,
    crop_bbox_norm: Sequence[int],
    highlight_box_norm: Optional[Sequence[int]] = None,
    label: str = "",
) -> bytes:
    """Render a PNG crop of ``crop_bbox_norm`` with an optional highlighted candidate box."""
    crop_norm = validate_bbox(list(crop_bbox_norm), name="crop_bbox")
    x0, y0, x1, y1 = bbox_to_pixels(crop_norm, frame.width, frame.height)
    cw, ch = x1 - x0, y1 - y0

    if Image is not None:
        img = Image.frombytes("RGB", (frame.width, frame.height), frame.rgb_bytes).crop((x0, y0, x1, y1))
        if highlight_box_norm is not None:
            hx0, hy0, hx1, hy1 = bbox_to_pixels(highlight_box_norm, frame.width, frame.height)
            rx0 = max(0, min(cw - 1, hx0 - x0))
            ry0 = max(0, min(ch - 1, hy0 - y0))
            rx1 = max(rx0 + 1, min(cw - 1, hx1 - x0))
            ry1 = max(ry0 + 1, min(ch - 1, hy1 - y0))
            draw = ImageDraw.Draw(img)
            draw.rectangle([rx0, ry0, rx1, ry1], outline=(255, 64, 64), width=3)
            if label:
                tx = max(0, rx0)
                ty = max(0, ry0 - 14)
                draw.text((tx, ty), label[:64], fill=(255, 64, 64))
        buf = io.BytesIO()
        img.save(buf, format="PNG")
        return buf.getvalue()

    _, _, cropped_rgb = _crop_rgb_fallback(frame, x0, y0, x1, y1)
    return _encode_rgb_png(cw, ch, cropped_rgb)


def _extract_roi_rgb_array(frame: FrameSnapshot, roi: Optional[Sequence[int]] = None):
    if np is None:
        return None
    arr = np.frombuffer(frame.rgb_bytes, dtype=np.uint8).reshape((frame.height, frame.width, 3))
    if roi is not None:
        norm = validate_bbox(list(roi), name="roi")
        x0, y0, x1, y1 = bbox_to_pixels(norm, frame.width, frame.height)
        return arr[y0:y1, x0:x1]
    return arr


def compute_pixel_diff_ratio(
    frame_a: FrameSnapshot,
    frame_b: FrameSnapshot,
    roi: Optional[Sequence[int]] = None,
    channel_threshold: int = 8,
) -> float:
    """Fraction of pixels in ``roi`` whose RGB channels changed by more than ``channel_threshold``."""
    if frame_a.width != frame_b.width or frame_a.height != frame_b.height:
        return 1.0
    if frame_a.rgb_bytes == frame_b.rgb_bytes:
        return 0.0

    if np is not None:
        a = _extract_roi_rgb_array(frame_a, roi).astype(np.int16)
        b = _extract_roi_rgb_array(frame_b, roi).astype(np.int16)
        diff = np.abs(a - b).max(axis=2) > int(channel_threshold)
        return float(np.mean(diff))

    norm = validate_bbox(list(roi), name="roi") if roi is not None else [0, 0, 1000, 1000]
    x0, y0, x1, y1 = bbox_to_pixels(norm, frame_a.width, frame_a.height)
    stride = frame_a.width * 3
    changed = 0
    total = (x1 - x0) * (y1 - y0)
    thr = int(channel_threshold)
    for y in range(y0, y1):
        row_off = y * stride
        for x in range(x0, x1):
            p = row_off + x * 3
            if (
                abs(frame_a.rgb_bytes[p] - frame_b.rgb_bytes[p]) > thr
                or abs(frame_a.rgb_bytes[p + 1] - frame_b.rgb_bytes[p + 1]) > thr
                or abs(frame_a.rgb_bytes[p + 2] - frame_b.rgb_bytes[p + 2]) > thr
            ):
                changed += 1
    return changed / max(1, total)


def compute_ssim(
    frame_a: FrameSnapshot,
    frame_b: FrameSnapshot,
    roi: Optional[Sequence[int]] = None,
) -> float:
    """Compute structural similarity (SSIM in ``[0.0, 1.0]``) over ``roi`` (or full screen)."""
    if frame_a.width != frame_b.width or frame_a.height != frame_b.height:
        return 0.0
    if frame_a.rgb_bytes == frame_b.rgb_bytes:
        return 1.0

    c1 = (0.01 * 255.0) ** 2
    c2 = (0.03 * 255.0) ** 2

    if np is not None:
        a_rgb = _extract_roi_rgb_array(frame_a, roi)
        b_rgb = _extract_roi_rgb_array(frame_b, roi)
        if a_rgb.shape == b_rgb.shape and np.array_equal(a_rgb, b_rgb):
            return 1.0

        # Downsample large ROIs to <= 320px max side for ~1-2ms latency while keeping structure.
        h, w = a_rgb.shape[:2]
        stride = max(1, int(math.ceil(max(h, w) / 320.0)))
        if stride > 1:
            a_rgb = a_rgb[::stride, ::stride]
            b_rgb = b_rgb[::stride, ::stride]

        weights = np.array([0.299, 0.587, 0.114], dtype=np.float64)
        x = np.tensordot(a_rgb.astype(np.float64), weights, axes=([2], [0]))
        y = np.tensordot(b_rgb.astype(np.float64), weights, axes=([2], [0]))

        win = min(7, x.shape[0], x.shape[1])
        if uniform_filter is not None and win >= 3:
            mu_x = uniform_filter(x, size=win, mode="reflect")
            mu_y = uniform_filter(y, size=win, mode="reflect")
            sigma_x2 = np.maximum(0.0, uniform_filter(x * x, size=win, mode="reflect") - mu_x * mu_x)
            sigma_y2 = np.maximum(0.0, uniform_filter(y * y, size=win, mode="reflect") - mu_y * mu_y)
            sigma_xy = uniform_filter(x * y, size=win, mode="reflect") - mu_x * mu_y
            num = (2.0 * mu_x * mu_y + c1) * (2.0 * sigma_xy + c2)
            den = (mu_x * mu_x + mu_y * mu_y + c1) * (sigma_x2 + sigma_y2 + c2)
            ssim_val = float(np.mean(num / np.maximum(den, 1e-12)))
        else:
            mu_x = float(np.mean(x))
            mu_y = float(np.mean(y))
            sigma_x2 = float(np.var(x))
            sigma_y2 = float(np.var(y))
            sigma_xy = float(np.mean((x - mu_x) * (y - mu_y)))
            num = (2.0 * mu_x * mu_y + c1) * (2.0 * sigma_xy + c2)
            den = (mu_x * mu_x + mu_y * mu_y + c1) * (sigma_x2 + sigma_y2 + c2)
            ssim_val = num / max(den, 1e-12)
        return max(0.0, min(1.0, float(ssim_val)))

    # Pure-Python fallback
    norm = validate_bbox(list(roi), name="roi") if roi is not None else [0, 0, 1000, 1000]
    x0, y0, x1, y1 = bbox_to_pixels(norm, frame_a.width, frame_a.height)
    lum_a: List[float] = []
    lum_b: List[float] = []
    stride_bytes = frame_a.width * 3
    for yy in range(y0, y1):
        row_off = yy * stride_bytes
        for xx in range(x0, x1):
            p = row_off + xx * 3
            la = 0.299 * frame_a.rgb_bytes[p] + 0.587 * frame_a.rgb_bytes[p + 1] + 0.114 * frame_a.rgb_bytes[p + 2]
            lb = 0.299 * frame_b.rgb_bytes[p] + 0.587 * frame_b.rgb_bytes[p + 1] + 0.114 * frame_b.rgb_bytes[p + 2]
            lum_a.append(la)
            lum_b.append(lb)
    n = max(1, len(lum_a))
    mu_a = sum(lum_a) / n
    mu_b = sum(lum_b) / n
    var_a = sum((v - mu_a) ** 2 for v in lum_a) / n
    var_b = sum((v - mu_b) ** 2 for v in lum_b) / n
    cov = sum((va - mu_a) * (vb - mu_b) for va, vb in zip(lum_a, lum_b)) / n
    num = (2.0 * mu_a * mu_b + c1) * (2.0 * cov + c2)
    den = (mu_a * mu_a + mu_b * mu_b + c1) * (var_a + var_b + c2)
    return max(0.0, min(1.0, num / max(den, 1e-12)))


def compute_ssim_excluding_roi(
    frame_a: FrameSnapshot,
    frame_b: FrameSnapshot,
    container_roi: Optional[Sequence[int]] = None,
    exclude_roi: Optional[Sequence[int]] = None,
) -> float:
    """Compute SSIM over ``container_roi`` excluding pixels inside ``exclude_roi``."""
    if frame_a.width != frame_b.width or frame_a.height != frame_b.height:
        return 0.0
    if frame_a.rgb_bytes == frame_b.rgb_bytes:
        return 1.0
    if exclude_roi is None:
        return compute_ssim(frame_a, frame_b, roi=container_roi)

    c_roi = validate_bbox(list(container_roi), name="container_roi") if container_roi is not None else [0, 0, 1000, 1000]
    e_roi = validate_bbox(list(exclude_roi), name="exclude_roi")

    cx0, cy0, cx1, cy1 = bbox_to_pixels(c_roi, frame_a.width, frame_a.height)
    ex0, ey0, ex1, ey1 = bbox_to_pixels(e_roi, frame_a.width, frame_a.height)
    cw = cx1 - cx0
    ch = cy1 - cy0

    rx0 = max(0, ex0 - cx0)
    ry0 = max(0, ey0 - cy0)
    rx1 = min(cw, ex1 - cx0)
    ry1 = min(ch, ey1 - cy0)

    if rx1 <= rx0 or ry1 <= ry0:
        return compute_ssim(frame_a, frame_b, roi=c_roi)
    if rx0 == 0 and ry0 == 0 and rx1 == cw and ry1 == ch:
        return 1.0

    c1 = (0.01 * 255.0) ** 2
    c2 = (0.03 * 255.0) ** 2

    if np is not None:
        a_rgb = _extract_roi_rgb_array(frame_a, c_roi)
        b_rgb = _extract_roi_rgb_array(frame_b, c_roi)
        h, w = a_rgb.shape[:2]
        stride = max(1, int(math.ceil(max(h, w) / 320.0)))
        if stride > 1:
            a_rgb = a_rgb[::stride, ::stride]
            b_rgb = b_rgb[::stride, ::stride]
        dh, dw = a_rgb.shape[:2]
        drx0 = max(0, min(dw, (rx0 + stride - 1) // stride))
        dry0 = max(0, min(dh, (ry0 + stride - 1) // stride))
        drx1 = max(drx0, min(dw, int(math.ceil(rx1 / stride))))
        dry1 = max(dry0, min(dh, int(math.ceil(ry1 / stride))))

        excl = np.zeros((dh, dw), dtype=bool)
        excl[dry0:dry1, drx0:drx1] = True
        keep = ~excl
        if not np.any(keep):
            return 1.0

        weights = np.array([0.299, 0.587, 0.114], dtype=np.float64)
        x = np.tensordot(a_rgb.astype(np.float64), weights, axes=([2], [0]))
        y = np.tensordot(b_rgb.astype(np.float64), weights, axes=([2], [0]))

        y_masked = y.copy()
        y_masked[excl] = x[excl]
        if np.array_equal(x, y_masked):
            return 1.0

        win = min(7, dh, dw)
        if uniform_filter is not None and win >= 3:
            mu_x = uniform_filter(x, size=win, mode="reflect")
            mu_y = uniform_filter(y_masked, size=win, mode="reflect")
            sigma_x2 = np.maximum(0.0, uniform_filter(x * x, size=win, mode="reflect") - mu_x * mu_x)
            sigma_y2 = np.maximum(0.0, uniform_filter(y_masked * y_masked, size=win, mode="reflect") - mu_y * mu_y)
            sigma_xy = uniform_filter(x * y_masked, size=win, mode="reflect") - mu_x * mu_y
            num = (2.0 * mu_x * mu_y + c1) * (2.0 * sigma_xy + c2)
            den = (mu_x * mu_x + mu_y * mu_y + c1) * (sigma_x2 + sigma_y2 + c2)
            ssim_map = num / np.maximum(den, 1e-12)
            ssim_val = float(np.mean(ssim_map[keep]))
        else:
            xk = x[keep]
            yk = y[keep]
            mu_x = float(np.mean(xk))
            mu_y = float(np.mean(yk))
            sigma_x2 = float(np.var(xk))
            sigma_y2 = float(np.var(yk))
            sigma_xy = float(np.mean((xk - mu_x) * (yk - mu_y)))
            num = (2.0 * mu_x * mu_y + c1) * (2.0 * sigma_xy + c2)
            den = (mu_x * mu_x + mu_y * mu_y + c1) * (sigma_x2 + sigma_y2 + c2)
            ssim_val = num / max(den, 1e-12)
        return max(0.0, min(1.0, float(ssim_val)))

    # Pure-Python fallback
    lum_a: List[float] = []
    lum_b: List[float] = []
    stride_bytes = frame_a.width * 3
    for yy in range(cy0, cy1):
        row_off = yy * stride_bytes
        in_y = ey0 <= yy < ey1
        for xx in range(cx0, cx1):
            if in_y and ex0 <= xx < ex1:
                continue
            p = row_off + xx * 3
            la = 0.299 * frame_a.rgb_bytes[p] + 0.587 * frame_a.rgb_bytes[p + 1] + 0.114 * frame_a.rgb_bytes[p + 2]
            lb = 0.299 * frame_b.rgb_bytes[p] + 0.587 * frame_b.rgb_bytes[p + 1] + 0.114 * frame_b.rgb_bytes[p + 2]
            lum_a.append(la)
            lum_b.append(lb)
    if not lum_a:
        return 1.0
    n = len(lum_a)
    mu_a = sum(lum_a) / n
    mu_b = sum(lum_b) / n
    var_a = sum((v - mu_a) ** 2 for v in lum_a) / n
    var_b = sum((v - mu_b) ** 2 for v in lum_b) / n
    cov = sum((va - mu_a) * (vb - mu_b) for va, vb in zip(lum_a, lum_b)) / n
    num = (2.0 * mu_a * mu_b + c1) * (2.0 * cov + c2)
    den = (mu_a * mu_a + mu_b * mu_b + c1) * (var_a + var_b + c2)
    return max(0.0, min(1.0, num / max(den, 1e-12)))


def extract_roi_text_ocr(
    frame: FrameSnapshot,
    roi: Sequence[int],
    psm: int = 7,
    timeout: float = 2.0,
) -> Optional[str]:
    """Run local Tesseract OCR on ``roi`` of ``frame``, returning ``None`` if unavailable/failed."""
    tesseract_bin = shutil.which("tesseract")
    if not tesseract_bin:
        return None
    norm = validate_bbox(list(roi), name="roi")
    x0, y0, x1, y1 = bbox_to_pixels(norm, frame.width, frame.height)
    cw, ch = x1 - x0, y1 - y0
    if Image is not None:
        cropped = Image.frombytes("RGB", (frame.width, frame.height), frame.rgb_bytes).crop((x0, y0, x1, y1))
        min_side = min(cw, ch)
        if min_side < 60:
            scale = min(3.0, max(2.0, 60.0 / max(1, min_side)))
            new_w = max(1, int(round(cw * scale)))
            new_h = max(1, int(round(ch * scale)))
            resample = Image.Resampling.BICUBIC if hasattr(Image, "Resampling") else Image.BICUBIC
            cropped = cropped.resize((new_w, new_h), resample=resample)
        buf = io.BytesIO()
        cropped.save(buf, format="PNG")
        png_bytes = buf.getvalue()
    else:  # pragma: no cover
        cw_f, ch_f, cropped_rgb = _crop_rgb_fallback(frame, x0, y0, x1, y1)
        png_bytes = _encode_rgb_png(cw_f, ch_f, cropped_rgb)

    try:
        proc = subprocess.run(
            [tesseract_bin, "stdin", "stdout", "--psm", str(int(psm))],
            input=png_bytes,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=float(timeout),
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if proc.returncode != 0:
        return None
    return proc.stdout.decode("utf-8", errors="replace").strip()


class SystemOneClient:
    """Thin stdlib REST client for TypeSafe ``/v1/systemone`` and Gemini ``/v1beta/decisions``."""

    def __init__(
        self,
        api_key: str,
        model: Optional[str] = None,
        base_url: Optional[str] = None,
        timeout: float = 30.0,
        use_multipart: bool = True,
        provider: str = "auto",
        tls_context: Optional[ssl.SSLContext] = None,
        image_resolution: Optional[str] = None,
    ) -> None:
        self.provider, self.model, self.base_url = resolve_system_one_config(provider, model, base_url)
        if not api_key or not str(api_key).strip():
            label = "Gemini Decisions API" if self.provider == "gemini" else "TypeSafe System One"
            raise ValueError(f"{label} key must not be empty")
        raw_res = "" if image_resolution is None else str(image_resolution).strip().lower()
        if not raw_res or raw_res == "default":
            self.image_resolution: Optional[str] = None
        elif raw_res in SYSTEM_ONE_IMAGE_RESOLUTIONS:
            self.image_resolution = raw_res
        else:
            raise ValueError(
                f"Unsupported image_resolution {image_resolution!r}; "
                f"expected one of {list(SYSTEM_ONE_IMAGE_RESOLUTIONS)}"
            )
        if self.provider == "typesafe" and self.image_resolution is not None:
            raise ValueError("image_resolution is only supported for the 'gemini' System One provider")

        self.api_key = str(api_key).strip()
        self.timeout = float(timeout)
        self.use_multipart = bool(use_multipart)
        self.tls_context = tls_context

    @property
    def supports_box(self) -> bool:
        return self.provider != "gemini"

    def _models_url(self) -> str:
        parsed = urllib.parse.urlsplit(self.base_url)
        if self.provider == "gemini":
            path = parsed.path.rstrip("/")
            models_path = f"{path[:-len('/decisions')]}/models" if path.endswith("/decisions") else "/v1beta/models"
            return urllib.parse.urlunsplit((parsed.scheme, parsed.netloc, models_path, "", ""))
        return urllib.parse.urlunsplit((parsed.scheme, parsed.netloc, "/v1/models", "", ""))

    def list_models(self) -> Dict[str, Any]:
        headers = (
            {"x-goog-api-key": self.api_key}
            if self.provider == "gemini"
            else {"Authorization": f"Bearer {self.api_key}"}
        )
        req = urllib.request.Request(
            self._models_url(),
            headers=headers,
            method="GET",
        )
        try:
            with urllib.request.urlopen(req, timeout=self.timeout, context=self.tls_context) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            try:
                body = e.read().decode("utf-8", errors="replace")
                code = e.code
            finally:
                e.close()
            raise SystemOneApiError(code, body, provider=self.provider) from None
        except (urllib.error.URLError, TimeoutError, OSError) as e:
            raise SystemOneApiError(None, f"Network error: {e}", provider=self.provider) from None

    @staticmethod
    def _needs_images_header(
        questions: Dict[str, Dict[str, Any]],
        image_assets: Optional[Dict[str, Tuple[bytes, str]]],
    ) -> bool:
        if image_assets:
            return True
        return any(str(q.get("type", "")).lower() == "box" for q in questions.values() if isinstance(q, dict))

    def _encode_multipart(
        self,
        req_payload: Dict[str, Any],
        image_assets: Dict[str, Tuple[bytes, str]],
    ) -> Tuple[bytes, str]:
        boundary = f"----typesafe-{uuid.uuid4().hex}"
        assets_map: Dict[str, Dict[str, Any]] = {}
        file_parts: List[Tuple[str, bytes, str, str]] = []

        for idx, (ref, (raw_bytes, fmt)) in enumerate(image_assets.items()):
            norm_fmt = str(fmt or "png").lower()
            if norm_fmt == "jpg":
                norm_fmt = "jpeg"
            part_name = f"img_{idx}"
            assets_map[ref] = {"type": "image", "part": part_name}
            mime = "image/jpeg" if norm_fmt == "jpeg" else "image/png"
            ext = "jpg" if norm_fmt == "jpeg" else "png"
            file_parts.append((part_name, raw_bytes, mime, f"{part_name}.{ext}"))

        payload = dict(req_payload)
        payload["assets"] = assets_map

        chunks: List[bytes] = [
            (
                f"--{boundary}\r\n"
                f'Content-Disposition: form-data; name="request"\r\n'
                f"Content-Type: application/json\r\n\r\n"
            ).encode("utf-8")
            + json.dumps(payload, separators=(",", ":")).encode("utf-8")
            + b"\r\n"
        ]
        for part_name, raw_bytes, mime, filename in file_parts:
            chunks.append(
                (
                    f"--{boundary}\r\n"
                    f'Content-Disposition: form-data; name="{part_name}"; filename="{filename}"\r\n'
                    f"Content-Type: {mime}\r\n\r\n"
                ).encode("utf-8")
                + raw_bytes
                + b"\r\n"
            )
        chunks.append(f"--{boundary}--\r\n".encode("utf-8"))
        return b"".join(chunks), f"multipart/form-data; boundary={boundary}"

    def _encode_json(
        self,
        req_payload: Dict[str, Any],
        image_assets: Optional[Dict[str, Tuple[bytes, str]]],
    ) -> Tuple[bytes, str]:
        payload = dict(req_payload)
        if image_assets:
            assets_map: Dict[str, Dict[str, Any]] = {}
            for ref, (raw_bytes, fmt) in image_assets.items():
                norm_fmt = str(fmt or "png").lower()
                if norm_fmt == "jpeg":
                    norm_fmt = "jpeg"
                elif norm_fmt not in ("png", "jpg"):
                    norm_fmt = "png"
                assets_map[ref] = {
                    "type": "image",
                    "format": norm_fmt,
                    "data_base64": base64.b64encode(raw_bytes).decode("ascii"),
                }
            payload["assets"] = assets_map
        return json.dumps(payload, separators=(",", ":")).encode("utf-8"), "application/json"

    def _make_gemini_image_block(self, raw_bytes: bytes, fmt: str) -> Dict[str, Any]:
        raw_fmt = str(fmt or "png").strip().lower()
        if raw_fmt in _GEMINI_IMAGE_MIME_BY_FMT.values():
            mime = raw_fmt
        elif raw_fmt in _GEMINI_IMAGE_MIME_BY_FMT:
            mime = _GEMINI_IMAGE_MIME_BY_FMT[raw_fmt]
        else:
            raise ValueError(f"Unsupported image format for Gemini Decisions API: {fmt!r}")
        block: Dict[str, Any] = {
            "type": "image",
            "data": base64.b64encode(raw_bytes).decode("ascii"),
            "mime_type": mime,
        }
        if self.image_resolution is not None:
            block["resolution"] = self.image_resolution
        return block

    def _encode_gemini_input(
        self,
        state: Any,
        image_assets: Optional[Dict[str, Tuple[bytes, str]]],
    ) -> List[Dict[str, Any]]:
        assets = image_assets or {}
        paths_by_ref: Dict[str, List[str]] = {}

        def _extract(node: Any, path: str) -> Tuple[Any, bool]:
            if isinstance(node, str):
                if node in assets:
                    label = path if path else node
                    labels = paths_by_ref.setdefault(node, [])
                    if label not in labels:
                        labels.append(label)
                    return None, True
                return node, False
            if isinstance(node, dict):
                if not node:
                    return {}, False
                out_dict: Dict[Any, Any] = {}
                for k, v in node.items():
                    child_path = f"{path}.{k}" if path else str(k)
                    new_v, pruned = _extract(v, child_path)
                    if not pruned:
                        out_dict[k] = new_v
                if not out_dict:
                    return None, True
                return out_dict, False
            if isinstance(node, list):
                if not node:
                    return [], False
                out_list: List[Any] = []
                for idx, v in enumerate(node):
                    child_path = f"{path}.{idx}" if path else str(idx)
                    new_v, pruned = _extract(v, child_path)
                    if not pruned:
                        out_list.append(new_v)
                if not out_list:
                    return None, True
                return out_list, False
            return node, False

        remaining, was_pruned = _extract(state, "")
        blocks: List[Dict[str, Any]] = []
        if not was_pruned and remaining is not None:
            if isinstance(remaining, str):
                if remaining.strip():
                    blocks.append({"type": "text", "text": remaining})
            elif isinstance(remaining, (dict, list)):
                if remaining:
                    blocks.append(
                        {"type": "text", "text": json.dumps(remaining, ensure_ascii=False, separators=(",", ":"))}
                    )
            else:
                blocks.append({"type": "text", "text": json.dumps(remaining, ensure_ascii=False, separators=(",", ":"))})

        for ref in assets:
            if ref not in paths_by_ref:
                paths_by_ref[ref] = [ref]

        for ref, labels in paths_by_ref.items():
            prefix = "\n" if blocks else ""
            label_str = ", ".join(f"`{lbl}`" for lbl in labels)
            blocks.append({"type": "text", "text": f"{prefix}Image {label_str}:\n"})
            raw_bytes, fmt = assets[ref]
            blocks.append(self._make_gemini_image_block(raw_bytes, fmt))

        if not blocks:
            raise ValueError("Gemini Decisions API requires non-empty input")
        return blocks

    @staticmethod
    def _encode_gemini_questions(
        questions: Dict[str, Dict[str, Any]],
    ) -> Tuple[Dict[str, Dict[str, Any]], Dict[str, str]]:
        if len(questions) > GEMINI_DECISION_MAX_QUESTIONS:
            raise ValueError(
                f"Gemini Decisions API supports at most {GEMINI_DECISION_MAX_QUESTIONS} questions per request "
                f"(got {len(questions)})"
            )

        used_keys = {k for k in questions if isinstance(k, str) and _GEMINI_QUESTION_KEY_RE.fullmatch(k)}
        wire_questions: Dict[str, Dict[str, Any]] = {}
        key_map: Dict[str, str] = {}

        for idx, (orig_key, raw_q) in enumerate(questions.items()):
            if not isinstance(raw_q, dict):
                raise ValueError(f"Question {orig_key!r} must be an object, got {type(raw_q).__name__}")
            qtype = str(raw_q.get("type", "")).strip().lower()
            if qtype not in GEMINI_DECISION_QUESTION_TYPES:
                raise ValueError(
                    f"Question {orig_key!r} type {qtype!r} is not supported by Gemini Decisions API "
                    f"(supported: noul, choice, score)"
                )

            raw_instr = raw_q.get("instructions")
            instr_val: Any
            if isinstance(raw_instr, str):
                if not raw_instr.strip():
                    raise ValueError(f"Question {orig_key!r} instructions must not be empty")
                instr_val = raw_instr
            elif isinstance(raw_instr, dict):
                if (
                    raw_instr.get("type") != "text"
                    or not isinstance(raw_instr.get("text"), str)
                    or not raw_instr["text"].strip()
                ):
                    raise ValueError(f"Question {orig_key!r} TextContent instructions must contain non-empty text")
                instr_val = dict(raw_instr)
            elif isinstance(raw_instr, list):
                if not raw_instr:
                    raise ValueError(f"Question {orig_key!r} instructions list must not be empty")
                norm_blocks: List[Dict[str, Any]] = []
                combined_parts: List[str] = []
                for b in raw_instr:
                    if not isinstance(b, dict) or b.get("type") != "text" or not isinstance(b.get("text"), str):
                        raise ValueError(
                            f"Question {orig_key!r} instructions list must contain TextContent objects only"
                        )
                    norm_blocks.append(dict(b))
                    combined_parts.append(b["text"])
                if not "".join(combined_parts).strip():
                    raise ValueError(f"Question {orig_key!r} instructions must not be empty")
                instr_val = norm_blocks
            else:
                raise ValueError(f"Question {orig_key!r} instructions must be string, TextContent, or TextContent[]")

            q_out: Dict[str, Any] = {"type": qtype, "instructions": instr_val}
            if qtype == "noul":
                raw_crit = raw_q.get("criteria")
                if raw_crit is not None:
                    if not isinstance(raw_crit, dict):
                        raise ValueError(f"noul question {orig_key!r} criteria must be an object")
                    unknown = set(raw_crit.keys()) - {"true_description", "false_description"}
                    if unknown:
                        raise ValueError(
                            f"noul question {orig_key!r} has unsupported criteria keys: {sorted(unknown)}"
                        )
                    crit_out = {k: str(v) for k, v in raw_crit.items() if v is not None}
                    if crit_out:
                        q_out["criteria"] = crit_out
            elif qtype == "choice":
                raw_crit = raw_q.get("criteria")
                if not isinstance(raw_crit, dict):
                    raise ValueError(f"choice question {orig_key!r} requires a criteria object")
                if not (2 <= len(raw_crit) <= 255):
                    raise ValueError(
                        f"choice question {orig_key!r} requires 2 to 255 options (got {len(raw_crit)})"
                    )
                crit_out = {}
                for opt_k, opt_v in raw_crit.items():
                    ok = str(opt_k)
                    if not (1 <= len(ok) <= 128) or len(ok.encode("utf-8")) > 512:
                        raise ValueError(f"choice question {orig_key!r} option key {ok!r} exceeds length limits")
                    if ok != ok.strip():
                        raise ValueError(
                            f"choice question {orig_key!r} option key {ok!r} must not have leading or trailing spaces"
                        )
                    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or (ch.isspace() and ch != " ") for ch in ok):
                        raise ValueError(
                            f"choice question {orig_key!r} option key {ok!r} contains disallowed whitespace or control chars"
                        )
                    if ok in crit_out:
                        raise ValueError(f"choice question {orig_key!r} has duplicate option key {ok!r}")
                    if opt_v is None:
                        val_s = ""
                    elif isinstance(opt_v, str):
                        val_s = opt_v
                    else:
                        val_s = json.dumps(opt_v, ensure_ascii=False, separators=(",", ":"))
                    crit_out[ok] = val_s
                q_out["criteria"] = crit_out
            elif qtype == "score":
                raw_crit = raw_q.get("criteria")
                if not isinstance(raw_crit, (list, tuple)):
                    raise ValueError(f"score question {orig_key!r} requires a criteria list of level strings")
                if not (2 <= len(raw_crit) <= 255):
                    raise ValueError(
                        f"score question {orig_key!r} requires 2 to 255 levels (got {len(raw_crit)})"
                    )
                levels: List[str] = []
                for lv in raw_crit:
                    if lv is None:
                        raise ValueError(f"score question {orig_key!r} levels must be non-empty strings")
                    lv_s = lv if isinstance(lv, str) else str(lv)
                    if not lv_s.strip():
                        raise ValueError(f"score question {orig_key!r} levels must be non-empty strings")
                    levels.append(lv_s)
                q_out["criteria"] = levels

            if isinstance(orig_key, str) and _GEMINI_QUESTION_KEY_RE.fullmatch(orig_key):
                wire_key = orig_key
            else:
                n = idx
                while f"q_{n}" in used_keys:
                    n += 1
                wire_key = f"q_{n}"
                used_keys.add(wire_key)
            wire_questions[wire_key] = q_out
            key_map[wire_key] = orig_key

        return wire_questions, key_map

    def query(
        self,
        state: Any,
        questions: Dict[str, Dict[str, Any]],
        image_assets: Optional[Dict[str, Tuple[bytes, str]]] = None,
        model: Optional[str] = None,
        timeout: Optional[float] = None,
    ) -> Dict[str, Any]:
        """Evaluate ``questions`` in parallel against ``state`` via System One or Gemini Decisions."""
        if not questions:
            raise ValueError("System One query requires at least one question")
        deadline = time.monotonic() + timeout if timeout is not None else None
        key_map: Dict[str, str] = {}

        if self.provider == "gemini":
            input_blocks = self._encode_gemini_input(state, image_assets)
            wire_questions, key_map = self._encode_gemini_questions(questions)
            req_payload: Dict[str, Any] = {
                "model": str(model or self.model),
                "input": input_blocks,
                "questions": wire_questions,
            }
            body = json.dumps(req_payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
            headers: Dict[str, str] = {
                "x-goog-api-key": self.api_key,
                "Content-Type": "application/json",
            }
        else:
            req_payload = {
                "model": str(model or self.model),
                "state": state,
                "questions": questions,
            }
            use_images_hdr = self._needs_images_header(questions, image_assets)
            if image_assets and self.use_multipart:
                body, content_type = self._encode_multipart(req_payload, image_assets)
            else:
                body, content_type = self._encode_json(req_payload, image_assets)

            headers = {
                "Authorization": f"Bearer {self.api_key}",
                "Content-Type": content_type,
            }
            if use_images_hdr:
                headers[TYPESAFE_IMAGES_HEADER] = "true"

        for attempt in range(3):
            req = urllib.request.Request(
                self.base_url,
                data=body,
                headers=headers,
                method="POST",
            )
            remaining = deadline - time.monotonic() if deadline is not None else self.timeout
            if remaining <= 0:
                raise TimeoutError("System One query exceeded the caller's deadline")
            try:
                with urllib.request.urlopen(req, timeout=min(self.timeout, remaining), context=self.tls_context) as resp:
                    raw_resp = resp.read().decode("utf-8")
                try:
                    parsed = json.loads(raw_resp)
                except json.JSONDecodeError as e:
                    raise SystemOneApiError(
                        None, f"Invalid JSON response from System One API: {e}", provider=self.provider
                    ) from None
                if not isinstance(parsed, dict) or not isinstance(parsed.get("answers"), dict):
                    raise SystemOneApiError(
                        None, f"Unexpected System One response structure: {raw_resp[:300]}", provider=self.provider
                    )
                if self.provider == "gemini" and any(wk != ok for wk, ok in key_map.items()):
                    remapped = dict(parsed)
                    remapped["answers"] = {key_map.get(k, k): v for k, v in parsed["answers"].items()}
                    return remapped
                return parsed
            except urllib.error.HTTPError as e:
                try:
                    err_text = e.read().decode("utf-8", errors="replace")
                    code = e.code
                finally:
                    e.close()
                api_err = SystemOneApiError(code, err_text, provider=self.provider)
                if not api_err.is_retryable or attempt == 2:
                    raise api_err from None
            except OSError as e:
                if deadline is not None and time.monotonic() >= deadline:
                    raise TimeoutError("System One query exceeded the caller's deadline") from None
                if attempt == 2:
                    raise SystemOneApiError(None, f"Network error: {e}", provider=self.provider) from None
            backoff = 0.5 * (2**attempt)
            if deadline is not None and deadline - time.monotonic() <= backoff:
                raise TimeoutError("System One retry would exceed the caller's deadline")
            time.sleep(backoff)

        raise SystemOneApiError(None, "System One API failed after retries", provider=self.provider)
