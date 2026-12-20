# midiseq

[![CI](https://github.com/sophAi/midiseq/actions/workflows/ci.yml/badge.svg)](https://github.com/sophAi/midiseq/actions/workflows/ci.yml)

Linux 專用 **純 16-Channel ALSA Sequencer MIDI Sequencer**（不含任何 Audio 處理與內建音色定義）。
介面融合 **Cakewalk Pro Audio 9** 的高密度經典多重視窗風格、強化版 **Piano Roll**、**Tracker** 鍵盤輸入與 Pattern 區塊組曲法，並內建可非破壞性串接或即時 MIDI In 觸發的演算法子元件（和弦生成、琶音、音階量化）。

所有音色與混音預設交由外部音源管理（預設自動連線至 **`SYXG100-Hybrid / MIDI In`**，亦可隨時切換至其他 ALSA MIDI Out 裝置），播放時不會送出未經指定的 `ProgramChange` / `CC 7 (Vol)` / `CC 10 (Pan)`。

---

## 核心特色

* **即時 ALSA Sequencer 引擎 (`midiseq_core`)**
  * 獨立 RT 執行緒（`SCHED_FIFO` + `clock_nanosleep` 1ms 步進）與 Direct Output，低抖動、零鎖定（Lock-Free SPSC + 原子快照交換）
  * 16×128 `ActiveNoteTracker` 防卡音計數與沖刷機制（停止、靜音、切換區塊、Panic 自動補送 `NoteOff`）
  * 24 PPQ MIDI Clock (`0xF8` / `0xFA` / `0xFC`) 與即時 MIDI Thru / Live Processor Chain
  * 啟動自動偵測並連線至 `SYXG100-Hybrid / MIDI In`（不分大小寫比對），並透過 `snd_seq_query_port_subscribers` 同步真實連線狀態
* **統一 `MidiBlock` 與雙視角無損投影**
  * 以 `PPQ = 960` tick 為唯一真相來源
  * `TrackerProjection` 透過 `delay_ticks` 微時序欄與自動複音多欄配置，實現 **Piano Roll ↔ Tracker 100% 無損往復轉換**
* **演算法子元件與非破壞性管線**
  * 內建 `ScaleQuantizerProcessor`、`ChordGeneratorProcessor`（12 種和弦含 Diatonic 7th、轉位、Drop-2、Strum 掃弦延遲）與 `ArpeggiatorProcessor`（Up/Down/UpDown/DownUp/Order/Random/ChordPulse、1–4 八度、Gate、Latch、16-step 節奏遮罩）
  * 支援 **Non-destructive 即時渲染** 與 **Bake to Static Notes**，以及獨立的 **Live MIDI-In Algorithmic Rack**（停止播放時也能以自由運行時鐘彈奏和弦/琶音）
* **Cakewalk PA9 × Tracker Qt6 工作站 (`midiseq_gui`)**
  * 左側 16 軌軌道窗（`#`, `Act` 活動燈號, `Name`, `M`, `S`, `R`, `Ch`, `Key+`）對齊右側橫向 **Song Pattern Matrix**（連結別名、`Clone Unique`、`Bake`、播放進度高亮）
  * 停靠式 **Block Inspector**（即時調整演算法參數與 Tracker ASCII 預覽）
  * 強化版 **Piano Roll**（調性高亮、Ghost Notes、演算法虛線疊層、GM Drum Map、底部同步 Velocity 泳道）
  * 純鍵盤雙八度 **Tracker Editor**（`Edit Step`、Delay 微調、`OFF` 裁切、選區移調與 Velocity 線性內插）
  * 共用 `QUndoStack`（`Ctrl+Z` / `Ctrl+Shift+Z`）跨視角即時同步
  * `ALSA Ports...` 對話框支援 **`Connect SYXG100`**、**`Refresh MIDI Out`** 與 **`Refresh MIDI In`**
* **專案存取、SMF 與 SYXG100 內嵌 SysEx**
  * 零相依 JSON 專案檔（`.msq.json`，完整 UTF-8 `\uXXXX` 解碼與演算法鏈參數保存）
  * SMF Type 1 `.mid` 匯出（展開所有演算法鏈）與 Format 0/1 `.mid` 匯入（支援依小節數切片為 Matrix 區塊）
  * 支援匯入/內嵌 `syxg100-standalone` 交易式 **`.syx`** 批次設定（含 GM/GS/XG Reset 與自訂 Hex）；擴大 ALSA Output Pool (`65536`)、`-EAGAIN` 重試，並於 Stop 狀態透過非阻塞 `QTimer` 節流逐包傳送，避免塞爆 ALSA pool 或下游 64 KB pipe

---

## 目錄結構

```text
midiseq/
├── CMakeLists.txt
├── .github/workflows/ci.yml   # GitHub Actions (Ubuntu 24.04 + Qt6 + CTest)
├── include/midiseq/
│   ├── Types.hpp              # PPQ=960 時基、MidiMessage、NoteEvent、ScheduledEvent
│   ├── SpscRingBuffer.hpp     # Lock-Free 單生產者/單消費者環形緩衝區
│   ├── ActiveNoteTracker.hpp  # 16x128 防卡音計數與沖刷表
│   ├── Pattern.hpp            # SequenceData 與 CompiledPlaybackBuffer 快照編譯
│   ├── AlsaMidiBackend.hpp    # ALSA snd_seq 封裝、自動連線與節流 sendSysExBatch
│   ├── MidiProcessor.hpp      # ScaleQuantizer、ChordGenerator、Arpeggiator、ProcessorChain
│   ├── MidiBlock.hpp          # 統一 Tick 子元件（Non-destructive 與 Bake）
│   ├── TrackerProjection.hpp  # 無損 Tick ↔ Tracker Grid 雙向投影
│   ├── Song.hpp               # Tracker 式 Song Matrix 與 startup_sysex 欄位
│   ├── DemoSong.hpp           # CLI / GUI 共用 3-Step 12 小節演算法示範曲
│   ├── ProjectSerializer.hpp  # 零相依 JSON 專案檔 (.msq.json) 存取
│   ├── SmfIo.hpp              # SMF Type 1 匯出與 Format 0/1 匯入
│   ├── SysEx.hpp              # GM/GS/XG Reset、Hex 解析與二進位 .syx 讀寫
│   └── SequencerEngine.hpp    # 獨立 RT 執行緒排程引擎
├── src/
│   ├── core/                  # 核心靜態函式庫 midiseq_core
│   ├── cli/main.cpp           # CLI 原型 midiseq_cli
│   └── gui/                   # Qt6 Widgets 工作站 midiseq_gui
│       ├── MainWindow.*
│       ├── TrackMatrixWidget.*
│       ├── BlockInspectorWidget.*
│       ├── PianoRollWidget.*
│       ├── TrackerEditorWidget.*
│       ├── MidiPortsDialog.*
│       └── UndoCommands.hpp
└── tests/
    ├── test_phase1.cpp        # ALSA 後端、RingBuffer、Tracker 與引擎測試
    ├── test_phase2.cpp        # 無損投影、演算法鏈、Song Matrix 與即時 MIDI In 測試
    ├── test_phase5.cpp        # 無音色覆寫、JSON/UTF-8、SMF 與 .syx 節流批次測試
    ├── test_gui_phase3.cpp    # Track Matrix、Clone/Bake 與非阻塞 SysEx GUI 測試
    └── test_gui_phase4.cpp    # Piano Roll、Tracker 與 QUndoStack 同步 GUI 測試
```

---

## 建置需求與編譯

Ubuntu 24.04 / Debian 系統安裝相依套件：

```bash
sudo apt install cmake g++ libasound2-dev qt6-base-dev
```

> 若未安裝 `qt6-base-dev`，CMake 會自動略過 `midiseq_gui`，仍可建置 `midiseq_core`、`midiseq_cli` 與核心測試。

編譯與執行測試：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

---

## 使用方式

### Qt6 GUI 工作站

```bash
./build/midiseq_gui
```

* 啟動後自動嘗試連線 ALSA MIDI Out 至 **`SYXG100-Hybrid / MIDI In`**；可隨時從工具列 **`ALSA Ports...`** 點擊 **`Refresh MIDI Out` / `Refresh MIDI In`** 刷新裝置或切換目標。
* 建議搭配 `syxg100-standalone`：在 `syxg100-standalone` 匯出 **`.syx`** 後，於 `midiseq_gui` 使用 **`MIDI → Import .syx into Project (SYXG100)...`** 內嵌並儲存為 **`.msq.json`**，下次開啟專案即會在 Stop 狀態自動節流還原音源與 DSP 組態。

#### 常用快捷鍵

| 視窗 | 快捷鍵 | 功能 |
| :--- | :--- | :--- |
| 全域 | `Space` | 播放 |
| 全域 | `Ctrl+Z` / `Ctrl+Shift+Z` | Undo / Redo（跨視角同步） |
| 全域 | `F5` / `F6` | 開啟 Piano Roll / Tracker Editor |
| Tracker | `Z S X D C V G B H N J M` | 下八度音符輸入 |
| Tracker | `Q 2 W 3 E R 5 T 6 Y 7 U I` | 上八度音符輸入 |
| Tracker | `F1`–`F7` 或 `[` / `]` | 切換輸入八度 |
| Tracker | `` ` `` 或 `=` | 插入 `OFF`（裁切前音符長度） |
| Tracker | `Ctrl+Up / Down` | 微調 Delay（±10 ticks） |
| Tracker | `Alt+Up / Down` | 半音移調（配合 `Shift+Arrows` 選取範圍） |
| Tracker | `Delete` / `Backspace` | 清除儲存格 |

### CLI 工具 (`midiseq_cli`)

```bash
./build/midiseq_cli --list                                # 列出 ALSA MIDI Ports
./build/midiseq_cli --bpm 120                             # 自動連線 SYXG100-Hybrid 並播放示範曲
./build/midiseq_cli --connect 128:0 --bpm 120             # 指定輸出至 FluidSynth 或其他裝置
./build/midiseq_cli --load song.msq.json                  # 載入專案（自動節流送出內嵌 SysEx）
./build/midiseq_cli --syx setup.syx --connect 128:0       # 播放前節流送出外部 .syx
./build/midiseq_cli --export-mid demo.mid                 # 匯出 SMF Type 1 MIDI 檔
./build/midiseq_cli --dump-tracker                        # 以 ASCII 檢視子元件與 Bake 後 Tracker 網格
./build/midiseq_cli --live-chord --live-arp --in 20:0     # 透過 MIDI 鍵盤即時觸發和弦與琶音
```

完整選項：`--list`、`--connect <c:p>`、`--in <c:p>`、`--bpm <val>`、`--duration <sec>`、`--no-clock`、`--thru`、`--dump-tracker`、`--live-chord`、`--live-arp`、`--load <file.msq.json>`、`--syx <file.syx>`、`--export-mid <out.mid>`、`--sysex-reset <gm|gs|xg>`。
