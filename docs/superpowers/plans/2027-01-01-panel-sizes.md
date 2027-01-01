# 64x64 面板支援 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 每塊面板可設為 64x32 或 64x64，同一串可混接，Studio 預覽／排列／燒錄與韌體顯示都依實際尺寸。

**Architecture:** `layout.Panel` 多一個 `height`；chain 影格改為逐塊面板存放，寫成 PXG v3（排列表第 4 欄 = 面板高度）。韌體依「驅動高度」（有 64x64 就 64）初始化 HUB75，64x32 面板在 64 列模式下每列寫兩次（`rowmap`）；初始化失敗時自動降色深。

**Tech Stack:** Python 3.10+（stdlib + Pillow），ESP-IDF 5.5.6 C++17，ESP32-HUB75-MatrixPanel-DMA 3.0.14，原生 JS UI。

**Spec:** `docs/superpowers/specs/2027-01-01-panel-sizes-design.md`

## Global Constraints

- 面板寬固定 64；高只能是 32 或 64（`PANEL_HEIGHTS = (32, 64)`）。
- 1–8 塊（`MAX_PANELS` / `kMaxPanels` = 8，不變）。
- gif 分割區 3 MiB 不變；影格上限 `min(64, (3 MiB − 4096) // frame_bytes)`。
- 全 64x32 時韌體仍以 64x32 × N 初始化（E 腳不切換）。
- 不新增相依套件；不改分割表、sdkconfig。
- 使用者看到的訊息用繁體中文，風格同 `layout.py` 既有訊息。
- 不吞例外；外部輸入（layout.json、PXG、USB 指令）驗證型別與範圍。
- 測試指令：Studio `.venv-studio/bin/python -m unittest discover -s studio/tests -t studio`；韌體主機端測試與 build 用 `menu.sh` 的 do_tests 同一組 g++ 指令，以及 `idf.py build`。

## Review Focus

- 舊的 `layout.json`（沒有 `height`）→ 全部當 64x32 載入，不退回預設一塊。（Task 1 測試）
- 把一塊面板改成 64x64 後會和別塊重疊 → 拒絕並回中文訊息，排列不變。（Task 1、Task 6 測試）
- 已載入 64 格的 GIF，接著把面板改成 64x64 讓上限變 31 → 預覽回「最多 N 格」訊息，不當機。（Task 6 測試）
- PXG v3 的 header `panel_h` 和排列表高度不一致，或高度是 48 → 韌體 parse 失敗「bad panel height」。（Task 3 測試）
- `PXB IDENTIFY 2 32` 這種高度數量不符 → `PXB ERR`。（Task 4 測試）

---

### Task 1: layout.py 每塊面板的高度

**Files:**
- Modify: `studio/pixelboard/layout.py`
- Test: `studio/tests/test_layout.py`

**Interfaces:**
- Produces:
  - `PANEL_HEIGHTS = (32, 64)`，`VERSION = 2`（dict 格式；讀取接受 1 與 2）
  - `Panel(index, x, y, rotation, height=32)`（NamedTuple，`height` 有預設值）
  - `panel_size(rotation: int, height: int = PANEL_H) -> tuple[int, int]`
  - `heights(arr) -> list[int]`（依 index 順序）
  - `drive_height(arr) -> int`：有任何 64 → 64，否則 32
  - `is_mixed(arr) -> bool`
  - `set_height(arr, index: int, height: int) -> Arrangement`：找不到 / 高度不合法 / 改後重疊 → `LayoutError`
  - `preset(name, n, heights=None)`：`heights` 長度須為 n；一排 = x 累加寬度、一列 = y 累加高度、方格/蛇形 = 每欄取最寬、每列取最高當格子大小（蛇形仍 180°）
  - `resize(arr, n)`：新增的面板高度 32
  - `grid_shape(arr)`：高度不一致時回 `None`
  - `chain_frame(canvas_rgb, cw, ch, arr) -> bytes`：**逐塊面板**，面板 i 佔 `64 * h_i * 3` bytes、面板內 row-major，總長 `sum(64*h*3)`
  - `canvas_frame(chain_rgb, arr)`：上式的反函式
  - `to_dict` 每塊多 `"height"`；`from_dict` 缺 `height` → 32

- [ ] **Step 1: 寫失敗測試**（加在 `studio/tests/test_layout.py`）
  - `test_panel_defaults_to_64x32`：`Panel(0,0,0,0).height == 32`
  - `test_panel_size_64x64_any_rotation`：`panel_size(90, 64) == (64, 64)`；`panel_size(90) == (32, 64)`
  - `test_validate_rejects_height_48`：`LayoutError`
  - `test_drive_height_and_mixed`：`[32,32]` → 32、非 mixed；`[32,64]` → 64、mixed；`[64,64]` → 64、非 mixed
  - `test_set_height_grows_in_row`：`preset("row",2)` 把 1 號改 64 → `heights == [32,64]`
  - `test_set_height_overlap_rejected`：`preset("column",2)` 把 0 號改 64 → `LayoutError`，原 arr 不變
  - `test_preset_column_mixed_heights`：`preset("column",3,[32,64,32])` → y = 0, 32, 96
  - `test_preset_grid_mixed_no_overlap`：`preset("grid",4,[64,32,32,64])` → `validate` 通過、`bounds == (128, 128)`
  - `test_rotation_mapping_64x64`：單塊 64x64 rot90，canvas (63,0) ↔ local (0,0)；rot270 canvas (0,63) ↔ local (0,0)；四種旋轉 `canvas_to_panel(_local_to_canvas(...))` 對 64x64 全部點回到原值
  - `test_chain_frame_panel_major_mixed`：`[32,64]` 一排，長度 `64*32*3 + 64*64*3`；canvas (64,40) 的像素在 offset `(64*32 + 40*64 + 0) * 3`
  - `test_canvas_frame_roundtrip_mixed`：`canvas_frame(chain_frame(x))` 在面板內等於 x
  - `test_grid_shape_none_when_mixed`
  - `test_from_dict_without_height_is_32`（Review Focus 1）：v1 dict 無 `height` → 全 32；`load()` 讀這種檔不回退到預設
  - `test_to_dict_roundtrip_height`
  - 既有 `chain_frame` 測試若假設 row-major 全鏈，改成逐塊面板（全 64x32 時兩者不同）；**不刪測試**，只改期望值並在 commit 訊息說明。

- [ ] **Step 2: 跑測試確認失敗**，給使用者看失敗輸出
  Run: `.venv-studio/bin/python -m unittest tests.test_layout -v`（cwd `studio/`）
  Expected: 新測試 FAIL / ERROR（`height`、`set_height` 等不存在）

- [ ] **Step 3: 實作**。旋轉公式改用 `W-1 = 63`、`H-1 = height-1`（現在的 31/63 寫死要換掉）。

- [ ] **Step 4: 全部 Studio 測試通過**（`gifproc`、`app` 等呼叫 `panel_size(p.rotation)` 的地方改成 `panel_size(p.rotation, p.height)`）

- [ ] **Step 5: Commit** `feat(studio): per-panel 64x32 / 64x64 height in the arrangement model`

### Task 2: pxg.py v3

**Files:**
- Modify: `studio/pixelboard/pxg.py`
- Test: `studio/tests/test_pxg.py`
- Create: `test/host/fixtures/sample_v3.pxg`

**Interfaces:**
- Consumes: Task 1 `layout.heights`, `layout.drive_height`, `layout.chain_frame`
- Produces:
  - `VERSION = 3`
  - `frame_bytes(heights: Sequence[int]) -> int` = `sum(64*h*3)`
  - `max_frames(heights: Sequence[int]) -> int`
  - `pack(frames, arr, brightness, split)`：header `panel_h = drive_height`，排列表 `(x, y, rotation, height)`
  - `unpack(data) -> Animation`：讀 v1/v2/v3；`Animation.panels` 為 `[(x, y, rotation, height)]`（v2 height=32，v1 為 `[]`），新增 `Animation.heights: list[int]`，`Animation.panel_major: bool`（只有 v3 是 True）

- [ ] **Step 1: 寫失敗測試**
  - `test_max_frames_by_heights`：`[32]*8 → 63`、`[64]*3 → 64`、`[64]*4 → 63`、`[64]*8 → 31`、`[64]*7 → 36`
  - `test_pack_v3_header_and_table`：`[32,64]` 一排 → version 3、panel_h 64、table `(0,0,0,32)` `(64,0,0,64)`
  - `test_pack_all_32_header_h32`
  - `test_unpack_roundtrip_v3`
  - `test_unpack_still_reads_v2_fixture`（`test/host/fixtures/sample_v2.pxg`，heights 全 32，panel_major False）
  - `test_unpack_rejects_bad_height`（手改 table 高度為 48 並重算 CRC）
  - `test_unpack_rejects_header_height_mismatch`（table 有 64，header 寫 32）
  - `test_sample_v3_fixture_matches_pack`：3 塊 `(0,0,0,32) (64,0,0,64) (0,32,0,32)`，2 格 100/200 ms，frame 0 第一個像素 1,2,3，其餘 0，brightness 90，`pack(...)` 與 fixture 檔位元組完全相同
- [ ] **Step 2: 跑測試確認失敗**，給使用者看
- [ ] **Step 3: 實作**；用同一段 pack 程式產生 `test/host/fixtures/sample_v3.pxg`
- [ ] **Step 4: 全部 Studio 測試通過**（`app.py` 的 `pxg.max_frames(arr.n)` 改 `pxg.max_frames(layout.heights(arr))`）
- [ ] **Step 5: Commit** `feat(studio): PXG v3 with per-panel heights and panel-major frames`

### Task 3: 韌體讀 PXG v3

**Files:**
- Modify: `main/pxg.h`, `main/pxg.cpp`
- Test: `test/host/test_pxg.cpp`

**Interfaces:**
- Consumes: Task 2 的 `sample_v3.pxg`
- Produces（`pxg::View` 新欄位）：
  - `uint8_t drive_height;` 32 或 64
  - `uint8_t heights[kMaxChain];` v1/v2 全 32
  - `bool panel_major;` 只有 v3 為 true
  - `frame_bytes` = 各塊 `64*h*3` 的和
  - `kVersion = 3`；新錯誤字串 `"bad panel height"`

- [ ] **Step 1: 寫失敗測試**
  - `parses_v3_fixture`：chain 3、drive_height 64、heights {32,64,32}、panel_major、frame_bytes = `64*3*(32+64+32)`、frame 0 第一個像素 1,2,3
  - `v3_rejects_height_48`、`v3_rejects_header_h_mismatch`（Review Focus 4；在記憶體複本改 byte 並重算 CRC）
  - 既有 v1/v2 測試加斷言 heights 全 32、panel_major false
- [ ] **Step 2: 編譯並執行，確認失敗**，給使用者看
- [ ] **Step 3: 實作**（v3 時從 table 第 4 欄讀高度；header `panel_h` 必須等於最大高度）
- [ ] **Step 4: 所有 host 測試通過**
- [ ] **Step 5: Commit** `feat(firmware): read PXG v3 per-panel heights`

### Task 4: 韌體純邏輯：列對應、identify、IDENTIFY 指令

**Files:**
- Create: `main/rowmap.h`, `main/rowmap.cpp`, `test/host/test_rowmap.cpp`
- Modify: `main/identify.h/.cpp`, `main/cmd.h/.cpp`, `test/host/test_identify.cpp`, `test/host/test_cmd.cpp`, `main/CMakeLists.txt`（加 rowmap.cpp）, `menu.sh`（do_tests 加 rowmap）

**Interfaces:**
- Produces:
  - `int rowmap::drive_rows(int panel_h, int drive_h, int ly, int out[2])`：回傳寫入幾列（0/1/2）
    - `(32,32,ly)` → `{ly}`；`(64,64,ly)` → `{ly}`
    - `(32,64,p)` p<16 → `{p, p+16}`；p≥16 → `{p+16, p+32}`
    - ly 越界、`(64,32,*)`、其他高度 → 0
  - `void identify::draw(int n, const uint8_t *heights, const SetPixel &)`：`heights == nullptr` → 全 32；座標為 chain 座標 `(64*i + lx, ly)`，`ly < heights[i]`；框線包整塊，數字與箭頭位置不變
  - `cmd::Result` 加 `uint8_t heights[kMaxPanels]`；接受 `PXB IDENTIFY <n>`（全 32）或 `PXB IDENTIFY <n> h1 … hn`；錯誤 reason `"bad height"`（不是 32/64）、`"height count"`（數量不是 0 或 n）
- [ ] **Step 1: 寫失敗測試**（上面每個對應各一組；identify 測 64x64 面板底邊 ly=63 是框線色、32 高面板不畫到 ly=32；cmd 測 `PXB IDENTIFY 2 32` → Error "height count"（Review Focus 5）、`PXB IDENTIFY 2 32 48` → "bad height"、`PXB IDENTIFY 2 32 64` → heights {32,64}）
- [ ] **Step 2: 編譯並執行確認失敗**，給使用者看
- [ ] **Step 3: 實作**
- [ ] **Step 4: 所有 host 測試通過**
- [ ] **Step 5: Commit** `feat(firmware): row mapping for 64x32 panels on a 64-row chain, sized identify`

### Task 5: 韌體整合（main.cpp）

硬體 I/O，不強制 TDD；邏輯已在 Task 3、4 可測。

**Files:**
- Modify: `main/main.cpp`, `main/board_config.h`（只改註解）

**Interfaces:**
- Consumes: `pxg::View` 新欄位、`rowmap::drive_rows`、`identify::draw(n, heights, …)`、`cmd::Result::heights`
- Produces：
  - `create_panel(uint8_t chain, uint8_t drive_h, uint8_t brightness)`：`cfg` 用 `kPanelWidth, drive_h, chain`；`begin()` 失敗時依序以色深 8、7、6、5 重試（`cfg.setPixelColorDepthBits`），每次失敗 `destroy_panel()`，成功時 log 實際色深
  - 全域 `g_drive_h`、`g_heights[kMaxPanels]`；畫點一律經過 `put_pixel(x, y, r, g, b)` → `rowmap`
  - `draw_gif_frame`：`panel_major` 時逐塊讀，否則照舊 row-major（v1 swap 規則保留）
  - identify：以指令帶來的高度建 panel 並畫；`restore_display` 回到 `g_gif` 的高度
- [ ] **Step 1: 實作**
- [ ] **Step 2: `idf.py build` 無 main/ 警告；host 測試全過**
- [ ] **Step 3: Commit** `feat(firmware): drive 64-row chains and mixed 64x32/64x64 panels`

### Task 6: Studio 後端與介面

**Files:**
- Modify: `studio/pixelboard/app.py`, `studio/pixelboard/serialcmd.py`, `studio/pixelboard/gifproc.py`, `studio/pixelboard/ui/app.js`, `studio/pixelboard/ui/index.html`, `studio/pixelboard/ui/style.css`
- Test: `studio/tests/test_api.py`, `studio/tests/test_serialcmd.py`, `studio/tests/test_gifproc.py`

**Interfaces:**
- Consumes: Task 1、2
- Produces:
  - `StudioApi.set_panel_height(index: int, height: int) -> dict`：成功回 `_arrangement_state`；`LayoutError` → `_fail(user_message)`；燒錄或更新中 → 鎖定訊息（同其他排列 API）
  - `_arrangement_state` 多 `"mixed": bool`，`max_frames` 依高度
  - `_panel_rects` 用 `panel_size(p.rotation, p.height)`，每筆多 `"height"`
  - `serialcmd.identify(port, n, heights=None, ...)`：有 heights 時送 `PXB IDENTIFY n h1 … hn`；`StudioApi.identify` 一律帶高度
  - `gifproc.render` 分割模式用面板實際尺寸（`grid_shape` 已保證同尺寸）
  - UI：選中面板時顯示「64x32 / 64x64」切換；方塊依實際尺寸畫；混接時顯示警告文字「混接 64x32 與 64x64 前，請確認 64x32 面板輸入座第 8 腳不是 GND（見 README）」；影格上限文字沿用 `arrange-info`
- [ ] **Step 1: 寫失敗測試**
  - `test_set_panel_height_ok`、`test_set_panel_height_overlap_returns_message`（Review Focus 2）、`test_set_panel_height_locked_while_flashing`
  - `test_preview_frame_limit_after_switch_to_64`（Review Focus 3）：8 塊、64 格 GIF，全改 64 → `render_preview` 回 `ok False`，訊息含「最多 31 格」
  - `test_identify_sends_heights`：`PXB IDENTIFY 2 32 64\n`
  - `test_identify_without_heights_unchanged`
- [ ] **Step 2: 跑測試確認失敗**，給使用者看
- [ ] **Step 3: 實作後端，再改 UI**
- [ ] **Step 4: Studio 全部測試通過；用 `studio/run_studio.py` 在 WSLg 開視窗，手動檢查切換尺寸、拖曳吸附、預設排列、預覽**
- [ ] **Step 5: Commit** `feat(studio): choose 64x32 or 64x64 per panel`

### Task 7: 命令列工具與文件

**Files:**
- Modify: `tools/pack_gif.py`（`--layout` 讀含 `height` 的 JSON；`--chain` 產生全 64x32）、`README.md`（支援的面板型號表、混接說明、第 8 腳檢查方式、影格上限、色深自動降級）
- Test: `studio/tests/` 中既有 pack_gif 測試若有就擴充；沒有就在 Task 2 的 pack 測試涵蓋
- [ ] **Step 1: 修改並跑 `menu.sh` do_tests 全過**
- [ ] **Step 2: Commit** `docs: supported panel sizes and mixed chains`

### Task 8: 上機驗證（燒錄前先問使用者）

- [ ] **Step 1: 問使用者同意後**，用 Studio 對目前兩塊 64x32 燒錄（會走 update_firmware）
- [ ] **Step 2: 看 log**：`pxg: … chain=2`、`HUB75 init OK: 64x32 chain=2 … depth 8`
- [ ] **Step 3: 使用者目視**：眼睛動畫、亮度與更新前相同；「顯示編號」兩塊正確
- [ ] **Step 4: 列出等有 64x64 面板時的手動驗證步驟**（先確認第 8 腳 → 單塊 64x64 → 64x64+64x32 混接 → 8 塊時的色深 log）
