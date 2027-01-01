"""Panel arrangement model: where each 64x32 or 64x64 HUB75 panel sits on the canvas.

Pure geometry (stdlib only). Panel-local coordinates (lx 0..63, ly 0..height-1) have ly=0 on the
panel's "up" side (the way the identify arrow points). rotation is the number of degrees the
panel is turned clockwise as seen from the front. Chain order is the panel index: the chain
buffer is panel-major, panel i's 64 x height RGB888 block (row-major) follows panel i-1's.
"""
import json
import logging
import math
import os
import pathlib
import tempfile
from typing import NamedTuple, Optional

log = logging.getLogger(__name__)

PANEL_W = 64
PANEL_H = 32  # default height; a panel is 64x32 or 64x64
PANEL_HEIGHTS = (32, 64)
MAX_PANELS = 8
ROTATIONS = (0, 90, 180, 270)
COORD_LIMIT = 4096
SNAP_THRESHOLD = 8
VERSION = 2  # layout.json format; version 1 files (no "height") are still read


class LayoutError(Exception):
    """Invalid arrangement, with a plain-language message for the user."""

    def __init__(self, user_message: str):
        super().__init__(user_message)
        self.user_message = user_message


class Panel(NamedTuple):
    index: int
    x: int
    y: int
    rotation: int
    height: int = PANEL_H


class Arrangement(NamedTuple):
    panels: tuple

    @property
    def n(self) -> int:
        return len(self.panels)


def _make(panels) -> Arrangement:
    return Arrangement(tuple(sorted(panels, key=lambda p: p.index)))


def panel_size(rotation: int, height: int = PANEL_H):
    """(width, height) on the canvas of a 64 x `height` panel turned by `rotation`."""
    return (PANEL_W, height) if rotation in (0, 180) else (height, PANEL_W)


def heights(arr: Arrangement) -> list:
    return [p.height for p in arr.panels]


def drive_height(arr: Arrangement) -> int:
    """Rows the whole chain is driven with: 64 as soon as one panel is 64x64."""
    return max(heights(arr), default=PANEL_H)


def is_mixed(arr: Arrangement) -> bool:
    return len(set(heights(arr))) > 1


def _valid_height(h) -> bool:
    return _is_int(h) and h in PANEL_HEIGHTS


def _rect(p: Panel):
    w, h = panel_size(p.rotation, p.height)
    return p.x, p.y, p.x + w, p.y + h


def _overlaps(a: Panel, b: Panel) -> bool:
    ax0, ay0, ax1, ay1 = _rect(a)
    bx0, by0, bx1, by1 = _rect(b)
    return ax0 < bx1 and bx0 < ax1 and ay0 < by1 and by0 < ay1


def validate(arr: Arrangement) -> None:
    panels = arr.panels
    if not 1 <= len(panels) <= MAX_PANELS:
        raise LayoutError(f"面板數量必須是 1 到 {MAX_PANELS} 塊")
    if sorted(p.index for p in panels) != list(range(len(panels))):
        raise LayoutError("面板編號必須是從 0 開始的連續數字,且不能重複")
    for p in panels:
        if p.rotation not in ROTATIONS:
            raise LayoutError("面板旋轉角度只能是 0、90、180 或 270 度")
        if not _valid_height(p.height):
            raise LayoutError("面板尺寸只能是 64x32 或 64x64")
        if not (-COORD_LIMIT <= p.x <= COORD_LIMIT and -COORD_LIMIT <= p.y <= COORD_LIMIT):
            raise LayoutError("面板位置超出可用範圍")
    for i, a in enumerate(panels):
        for b in panels[i + 1:]:
            if _overlaps(a, b):
                raise LayoutError("面板之間不能重疊")


def normalize(arr: Arrangement) -> Arrangement:
    if not arr.panels:
        raise LayoutError("至少需要一塊面板")
    dx = min(p.x for p in arr.panels)
    dy = min(p.y for p in arr.panels)
    return _make(p._replace(x=p.x - dx, y=p.y - dy) for p in arr.panels)


def bounds(arr: Arrangement):
    norm = normalize(arr)
    return (max(_rect(p)[2] for p in norm.panels), max(_rect(p)[3] for p in norm.panels))


def _best(current: int, candidates, threshold: int) -> int:
    near = [c for c in candidates if abs(c - current) <= threshold]
    return min(near, key=lambda c: abs(c - current)) if near else current


def snap(arr: Arrangement, index: int, x: int, y: int, threshold: int = SNAP_THRESHOLD) -> Arrangement:
    """Move panel `index` to (x, y), snapping edges to other panels within `threshold`."""
    moving = next((p for p in arr.panels if p.index == index), None)
    if moving is None:
        raise LayoutError("找不到這塊面板")
    mw, mh = panel_size(moving.rotation, moving.height)
    xs, ys = [], []
    for o in arr.panels:
        if o.index == index:
            continue
        ox0, oy0, ox1, oy1 = _rect(o)
        # opposite edges touching, then parallel edges aligned
        xs += [ox1, ox0 - mw, ox0, ox1 - mw]
        ys += [oy1, oy0 - mh, oy0, oy1 - mh]
    moved = moving._replace(x=_best(x, xs, threshold), y=_best(y, ys, threshold))
    if any(_overlaps(moved, o) for o in arr.panels if o.index != index):
        return arr
    return _make([moved if p.index == index else p for p in arr.panels])


def set_height(arr: Arrangement, index: int, height: int) -> Arrangement:
    """Panel `index` becomes 64 x `height`; its top-left corner stays where it is."""
    if not _valid_height(height):
        raise LayoutError("面板尺寸只能是 64x32 或 64x64")
    target = next((p for p in arr.panels if p.index == index), None)
    if target is None:
        raise LayoutError("找不到這塊面板")
    changed = target._replace(height=height)
    if any(_overlaps(changed, o) for o in arr.panels if o.index != index):
        raise LayoutError("改成這個尺寸會和旁邊的面板重疊，請先把它移開，或重新套用排列方式")
    out = _make([changed if p.index == index else p for p in arr.panels])
    validate(out)
    return out


def resize(arr: Arrangement, n: int) -> Arrangement:
    if isinstance(n, bool) or not isinstance(n, int) or not 1 <= n <= MAX_PANELS:
        raise LayoutError(f"面板數量必須是 1 到 {MAX_PANELS} 塊")
    panels = list(arr.panels)
    if n < len(panels):
        return _make(panels[:n])
    right = max((_rect(p)[2] for p in panels), default=0)
    while len(panels) < n:
        p = Panel(len(panels), right, 0, 0)
        panels.append(p)
        right += PANEL_W
    return _make(panels)


def preset(name: str, n: int, panel_heights=None) -> Arrangement:
    """Standard arrangement of n panels; panel_heights (one per panel, default all 32) sets each size."""
    if isinstance(n, bool) or not isinstance(n, int) or not 1 <= n <= MAX_PANELS:
        raise LayoutError(f"面板數量必須是 1 到 {MAX_PANELS} 塊")
    hs = [PANEL_H] * n if panel_heights is None else list(panel_heights)
    if len(hs) != n or not all(_valid_height(h) for h in hs):
        raise LayoutError("面板尺寸只能是 64x32 或 64x64，且每塊面板都要有一個尺寸")
    if name == "row":
        panels = [Panel(i, PANEL_W * i, 0, 0, hs[i]) for i in range(n)]
    elif name == "column":
        panels = [Panel(i, 0, sum(hs[:i]), 0, hs[i]) for i in range(n)]
    elif name in ("grid", "snake"):
        cols = math.ceil(math.sqrt(n))
        row_h = [max(hs[r:r + cols]) for r in range(0, n, cols)]  # each grid row as tall as its tallest panel
        panels = []
        for i in range(n):
            row, col = divmod(i, cols)
            y = sum(row_h[:row])
            if name == "snake" and row % 2 == 1:
                panels.append(Panel(i, PANEL_W * (cols - 1 - col), y, 180, hs[i]))
            else:
                panels.append(Panel(i, PANEL_W * col, y, 0, hs[i]))
    else:
        raise LayoutError("不認識的排列方式")
    return _make(panels)


def grid_shape(arr: Arrangement) -> Optional[tuple]:
    """(rows, cols, row-major panel index list) if panels form a full grid, else None."""
    panels = arr.panels
    if not panels or len({p.rotation for p in panels}) != 1 or len({p.height for p in panels}) != 1:
        return None
    ys = sorted({p.y for p in panels})
    xs = sorted({p.x for p in panels})
    if len(ys) * len(xs) != len(panels):
        return None
    cells = {(p.y, p.x): p.index for p in panels}
    if len(cells) != len(panels):
        return None
    return len(ys), len(xs), [cells[(y, x)] for y in ys for x in xs]


def _local_to_canvas(p: Panel, lx: int, ly: int):
    r, last_x, last_y = p.rotation, PANEL_W - 1, p.height - 1
    if r == 0:
        return p.x + lx, p.y + ly
    if r == 90:
        return p.x + last_y - ly, p.y + lx
    if r == 180:
        return p.x + last_x - lx, p.y + last_y - ly
    return p.x + ly, p.y + last_x - lx


def canvas_to_panel(p: Panel, cx: int, cy: int):
    """Panel-local (lx, ly) for canvas pixel (cx, cy), or None if outside the panel."""
    r, last_x, last_y = p.rotation, PANEL_W - 1, p.height - 1
    dx, dy = cx - p.x, cy - p.y
    if r == 0:
        lx, ly = dx, dy
    elif r == 90:
        lx, ly = dy, last_y - dx
    elif r == 180:
        lx, ly = last_x - dx, last_y - dy
    else:
        lx, ly = last_x - dy, dx
    if 0 <= lx < PANEL_W and 0 <= ly < p.height:
        return lx, ly
    return None


def _block_offsets(arr: Arrangement) -> list:
    """Byte offset of each panel's block in the panel-major chain buffer, plus the total at the end."""
    offsets = [0]
    for p in arr.panels:
        offsets.append(offsets[-1] + PANEL_W * p.height * 3)
    return offsets


def chain_frame(canvas_rgb: bytes, cw: int, ch: int, arr: Arrangement) -> bytes:
    """Map an RGB888 canvas (already normalized size) to the panel-major chain buffer."""
    validate(arr)
    if len(canvas_rgb) != cw * ch * 3:
        raise LayoutError("畫面大小與排列不符")
    norm = normalize(arr)
    offsets = _block_offsets(norm)
    out = bytearray(offsets[-1])
    for p in norm.panels:
        base = offsets[p.index]
        for ly in range(p.height):
            for lx in range(PANEL_W):
                cx, cy = _local_to_canvas(p, lx, ly)
                if not (0 <= cx < cw and 0 <= cy < ch):
                    continue
                s = (cy * cw + cx) * 3
                d = base + (ly * PANEL_W + lx) * 3
                out[d:d + 3] = canvas_rgb[s:s + 3]
    return bytes(out)


def canvas_frame(chain_rgb: bytes, arr: Arrangement):
    """Inverse of chain_frame: (canvas bytes, cw, ch); pixels outside every panel are black."""
    validate(arr)
    norm = normalize(arr)
    offsets = _block_offsets(norm)
    if len(chain_rgb) != offsets[-1]:
        raise LayoutError("畫面大小與面板數量不符")
    cw, ch = bounds(norm)
    out = bytearray(cw * ch * 3)
    for p in norm.panels:
        base = offsets[p.index]
        for ly in range(p.height):
            for lx in range(PANEL_W):
                cx, cy = _local_to_canvas(p, lx, ly)
                s = base + (ly * PANEL_W + lx) * 3
                d = (cy * cw + cx) * 3
                out[d:d + 3] = chain_rgb[s:s + 3]
    return bytes(out), cw, ch


def to_dict(arr: Arrangement) -> dict:
    return {
        "version": VERSION,
        "panels": [{"index": p.index, "x": p.x, "y": p.y, "rotation": p.rotation, "height": p.height}
                   for p in arr.panels],
    }


def _is_int(v) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def from_dict(d) -> Arrangement:
    if not isinstance(d, dict) or not isinstance(d.get("panels"), list):
        raise LayoutError("排列資料格式不正確")
    panels = []
    for item in d["panels"]:
        if not isinstance(item, dict):
            raise LayoutError("排列資料格式不正確")
        vals = [item.get(k) for k in ("index", "x", "y", "rotation")]
        vals.append(item.get("height", PANEL_H))  # version 1 files have no height: 64x32
        if not all(_is_int(v) for v in vals):
            raise LayoutError("排列資料格式不正確")
        panels.append(Panel(*vals))
    arr = _make(panels)
    validate(arr)
    return arr


def load(path) -> Arrangement:
    """Read an arrangement; never raises for bad content (falls back to one panel)."""
    path = pathlib.Path(path)
    try:
        with open(path, "r", encoding="utf-8") as f:
            return from_dict(json.load(f))
    except FileNotFoundError:
        log.warning("layout file %s not found, using default", path)
    except (OSError, ValueError, LayoutError) as e:
        log.warning("layout file %s unusable (%s), using default", path, e)
    except RecursionError:  # absurdly deep nesting in a hand-edited or corrupt file
        log.warning("layout file %s nested too deeply, using default", path)
    return preset("row", 1)


def save(path, arr: Arrangement) -> None:
    """Writes the arrangement atomically: a temp file in the same directory, then os.replace().

    A failed write (disk full, killed mid-way) leaves the previous file intact. OSError is
    logged and re-raised.
    """
    validate(arr)
    path = pathlib.Path(path)
    tmp = None
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=path.parent)
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump(to_dict(arr), f)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
        tmp = None
    except OSError:
        log.exception("could not save layout to %s", path)
        raise
    finally:
        if tmp is not None:
            try:
                os.unlink(tmp)
            except OSError as exc:
                log.warning("could not remove temp file %s: %s", tmp, exc)
