# midiseq

[![CI](https://github.com/sophAi/midiseq/actions/workflows/ci.yml/badge.svg)](https://github.com/sophAi/midiseq/actions/workflows/ci.yml)

Linux 專用 **純 16-Channel ALSA Sequencer MIDI 工作站**（不含 Audio 混音引擎與內建音色定義）。
介面融合 **Cakewalk Pro Audio 9** 的高密度經典多重視窗風格、強化版 **Piano Roll**、**Tracker** 鍵盤輸入、**Event List** 雙向編輯與 **Block Studio** 演算法工坊，內建 **12 款非破壞性 MIDI Insert FX**、**Dummy-CC 參數調變矩陣**與 **12 組曲風 FX Chain Presets**。

所有音色與混音預設交由外部音源管理（預設自動連線至 **`HybridSynths / MIDI In`**，亦可隨時切換至其他 ALSA MIDI Out 裝置），播放時不會送出未經指定的 `ProgramChange` / `CC 7 (Vol)` / `CC 10 (Pan)`（僅於 Tracks 明確設定初始值或啟用 Global Volume Automation 時送出）。

---

## 核心特色

### 1. 即時 ALSA Sequencer 引擎與三階段編譯效能架構 (`midiseq_core`)
* **低抖動 RT 排程引擎**：獨立 RT 執行緒（`SCHED_FIFO` + `clock_nanosleep` 1ms 步進）與 Direct Output，零鎖定架構（Lock-Free SPSC + 原子快照交換）；`AlsaMidiBackend::seq_mutex_` 啟用 **`PiMutex`（`PTHREAD_PRIO_INHERIT`）** 防止優先權反轉。
* **防卡音與即時同步**：16×128 `ActiveNoteTracker` 計數與沖刷機制（停止、靜音、切換區塊、Panic 自動補送 `NoteOff`）；支援 24 PPQ MIDI Clock (`0xF8` / `0xFA` / `0xFC`，**預設關閉**並於 `QSettings` 持久化）、即時 MIDI Thru 與 Live Processor Chain。
* **Rec-Live 節拍器與 Count-In 預備拍**：
  * 提供 `Off` / `Audio`（獨立 ALSA PCM `"default"` 執行緒、預合成雙音高 Click；`Rec (Live)` 武裝期間保持 PCM 開啟、解除後 **15 秒**閒置自動釋放以避免 PipeWire 重組）/ `Ch10 Hi-Hat`（GM Closed Hi-Hat 42）三模式，**僅在 Live Recording 期間發聲**，音量百分比可於 Settings 調整。
  * 支援 `Off` / `1 Bar` / `2 Bars` Count-In 預備拍（預設 `1 Bar`），倒數期間保持 MIDI Thru、阻擋提前錄入並即時顯示 `CI bar/total:beat`。
* **三階段編譯效能優化架構**：
  * **Stage 1 — 持久型 Per-Block Render Cache**：以 128-bit 內容指紋（`RenderFingerprint`）跨次編譯及跨 `Song` 快照共享快取，精準追蹤音符、CC、12 款 FX 全部參數與條件式全域調性（`follow_song_scale`）；移動 Clip、調整 BPM / Global Automation 達成 0 FX 重算。
  * **Stage 2 — 條件式平行化 Multi-Block 渲染**：內建可重用固定 Worker Pool（預設 **2..4 執行緒**，可由 `MIDISEQ_COMPILE_THREADS` 覆寫；背景 worker 設為 **`SCHED_BATCH` + `nice 10`**），單次失效且含 FX 的 Block 數 **≥ 4** 時自動平行渲染，輸出與單執行緒 **bit-for-bit 完全一致**。
  * **Stage 3 — 背景非同步編譯 (`AsyncSongCompiler`)**：背景執行緒以 **`SCHED_BATCH` + `nice 10`** 運作，採動態 Debounce（停止 **`20 ms`** / 播放中 **`70 ms`**）、latest-wins 取消與 `applyWithOrderGuard()` 順序保護；`startup_sysex` 與 `hybridsynths_state_json` 均採 Copy-on-Write (`shared_ptr`) 共享，零主執行緒深拷貝。
* **HybridSynths 自動連線與本機 IPC (`control.sock`)**：
  * 啟動自動偵測並連線至 `HybridSynths / MIDI In`（不分大小寫比對）；`ALSA Ports...` 的 **`Connect HybridSynths`** 按鈕採**獨佔切換**，未開啟且系統已安裝時自動脫鉤啟動並等待就緒。
  * 透過 Unix Domain Socket（`$XDG_RUNTIME_DIR/hybridsynths/control.sock`，回退 `/tmp/hybridsynths-<uid>/control.sock`）支援 **`Save Project` / `Save Project As` 自動 Dump 全機狀態**寫入 `.msq.json`（`"hybridsynths_state"`，離線存檔必保留既有狀態），以及 **`Open Project` 自動啟動（`--no-autostart`）→ `apply_state(waitVstReady)` → 依最終 `alsaPort` 獨佔連線**（附 Stop 閘門與 Panic 強制取消）。

### 2. 12 款非破壞性 MIDI Insert FX 與 Dummy-CC 調變矩陣
所有 FX 支援 **Non-destructive 即時渲染（Piano Roll 幽靈音符預覽）**、**`Render to New Block`**、**`Bake In-Place`**、`.msq.json` / `.mfx.json` 序列化與繁體中文解說視窗（`?` / `F1`）：

| FX 名稱 | 類型 | 核心功能 |
| :--- | :--- | :--- |
| **`ChordProgression`** | Generator | 經典曲風和弦進行模板（Pop / Jazz / City Pop / Funk / Electronica 等）、Markov 隨機與自訂級數 |
| **`ChordGenerator`** | Transform | 25 種和弦品質（含 Maj9 / Min9 / Dom13 / Min11 / 6/9 / 9sus4 / m7b5 / Dim7 / 7b9 / 7#9）、Diatonic 和聲、轉位、Drop-2 與 Strum |
| **`ChordVariation`** | Transform | 多種指法與聲部變換（含 Drop-2/3、Guitar Fretboard、Quartal）、Cycle / Seeded Random 與前瞻一拍貪婪平滑 |
| **`ChordOptimizer`** | Block-Pass | **全區塊 Viterbi / Cyclic-DP 聲部最佳化器**：一次讀取整個 Block 所有和弦，自動混搭 Close / Open / Drop-2/3 / Piano Split 與轉位；支援 **Bass Strategy**（`Keep Root Bass` 預設 / `Smooth Slash` / `Free Inversion`）、**Low-Interval Guard**（防低音渾濁）、**Loop-Aware** 循環接縫、**Keep Top Melody** 鎖定主旋律與底部即時聲部移動量診斷摘要（`X → Y st`） |
| **`Arpeggiator`** | Transform | Up / Down / UpDown / DownUp / Order / Random / ChordPulse、1–4 八度、Gate、Latch 與 16 步視覺化節奏遮罩 |
| **`DrumPattern`** | Generator | 12 種曲風加權 Preset、2..32 步 Euclidean 多重節奏、6×16 自訂網格、Auto Fill、Crash、Hi-Hat Choke、12 步三連音 Feel 與 Swing |
| **`BasslineGenerator`** | Transform | Jazz Walking、City Pop Octave、Funk 16th Ghost、Acid 303 Slide 等貝斯線生成與自訂 16 步角色矩陣 |
| **`RhythmComp`** | Transform | Jazz Charleston、City Pop EP、Funk 16th Guitar、Trance Gate 等切分伴奏／閘門與雙向掃弦 |
| **`GrooveHumanizer`** | Transform | 8th/16th Swing、Forward Pocket、力度重音模板（Backbeat / Downbeat / Jazz Ride）與保持和弦齊奏的人性化微調 |
| **`MidiModulator`** | Generator / Transform | Sidechain Pump / Sine / Tri / Saw / Square / 16-Step CC 波形調變器（支援 Always 或 While Notes Held） |
| **`MidiNoteEcho`** | Transform | 節拍同步 MIDI 延遲回音、力度衰減、音長縮放、逐次移調（Shimmer）與音階量化 |
| **`ScaleQuantizer`** | Transform | 9 種常用音階量化（可跟隨 Song Key/Scale 或獨立指定） |

* **Flattened Dummy-CC 調變矩陣（全部 12 款 FX 全覆蓋）**：
  * 所有 FX 編輯視窗皆可點擊參數名稱標籤或 Checkbox 旁小 `[CC]` 按鈕，將參數綁定至 Dummy CC（預設推薦 `CC50–CC60`），支援 **Direct / Linear / Stepped** 映射與 **1-對-多廣播**。
  * 在單一 Block 不同時間點插入不同數值的 Dummy CC，即可動態切換和弦品質、指法或 `ChordOptimizer` 的 `Voicing Pool` / `Openness`；渲染與匯出時自動攔截 Dummy CC，絕不外洩至外部音源或 SMF。
  * 內建 **`CC`（`BlockCcMatrixDialog`）總覽表**（一鍵跳轉對應 Piano Roll Lane）與 **Event List 第 6 欄 `FX Param`**（雙向即時解碼與下拉／數值修改）。
* **FX Chain Presets (`.mfx.json`)**：
  * 支援自訂資料夾載入（**Replace / Append**）、匯入／匯出與 Tag 帶入。
  * 內建 **12 組曲風 Starter Presets**：涵蓋 **Jazz / City Pop / Funk / Electronica / Pop / Ballad / Cinematic**（含 4 組 `ChordOptimizer` 示範：`Pop Smooth Piano Chords`、`Ballad Piano Split Chords`、`Jazz Smooth Slash Comp`、`Cinematic Open Strings Pad`）。

### 3. 三大專注工作區 Qt6 工作站 (`midiseq_gui`)
* **Tracks & Melody Arranger**：
  * Cakewalk PA9 風格 **16-Track 自由時間軸 Clip Timeline**：支援 Sub-Lanes（主軌＋子軌靜音）、每軌初始 Vol (`CC7`) / Pan (`CC10`)、7 檔 Zoom（`25% / 50% / 75% / 100% / 150% / 200% / 300%`）、Loop Range (`l`)、多選 Clone Unique (`c`)、空 Bar 隱藏下方編輯器。
  * **Bar 尺規 Marker / 垂直分隔線**：游標可移至 Bar 條（`Shift+左右鍵` 框選跨全軌時間區間），按 `Enter` 或雙擊開啟兩列式浮動輸入條（名稱、獨立 `Line` 勾選、6 色調色盤）；Transport 旁內建 **`Marker (/)` 自動補齊搜尋選單**（鍵盤上下鍵同步高亮並按 `Enter` 跳躍），搭配 **`Fill` 核取方塊**控制尺規膠囊與導覽列頂部 bar 條填色延伸，且匯出 `.mid` 時寫入標準 MIDI Marker (`0xFF 0x06`)。
  * **Song Overview 導覽列**＋可展開 **Global Automation**：**Global Volume (%)**（支援 `CC11` / `CC7` 切換與 4 層基準回溯）與 **SVG 向量節點 Tempo 曲線**（`40–240 BPM`，支援節點增刪、曲率調整與方向鍵微調）；導覽列可視範圍框內透明不填色，Marker 垂直線貫穿頂部 bar 條與全高。
  * 同步 **Melody / Clip 編輯區**（Piano Roll / Tracker / Event List），含 **Linear / Exp CC 與 Pitch Bend 繪製**、框選拖曳與方向鍵微調。
* **Block Studio**：
  * 左欄 **MIDI Insert FX Rack**（`+ Add FX`、`Presets`、`CC` 矩陣總覽、上下排序/Bypass、`Render to New Block`、`Bake In-Place`）。
  * 中欄 **Piano Roll / Tracker / Event List**（整合 Transport、Loop `l`、Ch 與 GM 音色選擇、`Rec (Live) (r)` / Overdub / Auto-Q / Step In / 節拍器）。
  * **Piano Roll × Tracker 統一鍵盤操作**：兩者皆採 **Q2 鍵盤音符輸入**（下八度 `Z S X D C V G B H N J M`、上八度 `Q..I`、`[` / `]` 切換八度；Piano Roll 附 `Oct` 輸入框與自動捲動跟隨核取方塊）；Piano Roll 支援**記憶上一編輯音符長度**、`Ctrl+C` 複製長度、`Ins` 沿用長度，且游標停於音符開頭時可直接輸入兩位數長度或以 **Keypad `-` / `+`** 調整 Velocity / CC / Pitch Bend（含 `Shift+方向鍵` 多選批次調整）。
  * 右欄 **Block Pool**（Tags / Desc 欄位、動態 Tag 下拉與 `#tag` 搜尋、上下排序同步 Clip Library、右鍵選單綁定 `d` / `n` / `Del`）。
* **Settings 分頁與介面最佳化**：
  * 集中管理 Tooltip 顯示秒數、各子視窗字型與 Zoom 預設、**`Marker Font` (`8–18 px` + Bar 尺規 `Ctrl+滾輪`)**、**`Marker Fill Opacity` (`10%–100%` 自動亮度文字對比)**、導覽列縮圖開關與可視框配色粗細、聚光燈暗幕透明度、FX 解說視窗字型大小、FX Preset 存放目錄、節拍器音量、Rec Count-In 預備拍，以及 **HybridSynths `Auto-dump on Save` / `Auto-launch & restore on Open`** 開關。
  * 移除底部 `statusBar()` 並將狀態與通知整併至頂端 Transport 工具列以節省垂直空間；全域採用佈景主題聯動之 **寶石藍捲軸**。
* 共用 `QUndoStack`（`Ctrl+Z` / `Ctrl+Shift+Z`）跨視角即時同步；支援 **聚光燈視窗導覽**（按住 `Tab` 顯示醒目框線與說明，搭配方向鍵或 `W/A/S/D` 單手切換子視窗）。

### 4. 專案存取、SMF、HybridSynths 整合與 Debian 打包
* 零相依 JSON 專案檔（`.msq.json`）與 FX Chain Preset（`.mfx.json`），完整保存 UTF-8、Block Metadata、Tags、FX 鏈、`cc_bindings`、Global Automation、Timeline **`markers`** 與 **`hybridsynths_state`**（格式 F1 原生狀態物件）。
* SMF Type 1 `.mid` 匯出（展開所有演算法鏈、Tempo/Volume 曲線與標準 MIDI Marker **`0xFF 0x06`**）與 Format 0/1 `.mid` 匯入。
* 支援匯入/內嵌 `hybridsynths` 交易式 **`.syx`** 批次設定（含 GM/GS/XG Reset 與自訂 Hex）；擴大 ALSA Output Pool (`65536`)，採用單次非阻塞 **`trySendSysEx()`** + Stop 閘門 + `SYXG` 大封包節流（上限 `10 ms`）與分級 **`END_BATCH` 冷卻（`400 ms` / `900 ms`）**。
* 內建 `./build_deb.sh` 與 `packaging/`（`.desktop`、SVG 圖示、`.msq.json` MIME 定義）。

---

## 目錄結構

```text
midiseq/
├── CMakeLists.txt
├── build_deb.sh                  # Debian / Ubuntu .deb 打包腳本
├── packaging/                    # midiseq.desktop, midiseq.svg, midiseq-mime.xml
├── .github/workflows/ci.yml      # GitHub Actions (Ubuntu 24.04 + Qt6 + CTest)
├── include/midiseq/
│   ├── Types.hpp                 # PPQ=960 時基、MidiMessage、NoteEvent、Global Automation 型別
│   ├── SpscRingBuffer.hpp        # Lock-Free 單生產者/單消費者環形緩衝區
│   ├── ActiveNoteTracker.hpp     # 16x128 防卡音計數與沖刷表
│   ├── Pattern.hpp               # SequenceData 與 CompiledPlaybackBuffer 快照編譯
│   ├── AlsaMidiBackend.hpp       # ALSA snd_seq 封裝、獨佔連線、PiMutex 與非阻塞 trySendSysEx
│   ├── PiMutex.hpp               # Linux PTHREAD_PRIO_INHERIT 互斥鎖封裝
│   ├── AudioMetronome.hpp        # 獨立 ALSA PCM 錄音節拍器（含武裝保活與 15 s 閒置釋放）
│   ├── MidiProcessor.hpp         # 12 款 MIDI Insert FX、Dummy-CC 矩陣與雜湊指紋
│   ├── MidiBlock.hpp             # 統一 Tick 子元件（指紋、Non-destructive 與 Bake）
│   ├── TrackerProjection.hpp     # 無損 Tick ↔ Tracker Grid 雙向投影
│   ├── Song.hpp                  # Clip Timeline / Matrix、Global Automation、共享快取與平行池
│   ├── AsyncSongCompiler.hpp     # Stage 3 背景非同步編譯執行緒與順序保護
│   ├── DemoSong.hpp              # CLI / GUI 共用示範曲
│   ├── ProjectSerializer.hpp     # .msq.json 與 .mfx.json 存取及 12 組 Starter Presets
│   ├── SmfIo.hpp                 # SMF Type 1 匯出與 Format 0/1 匯入
│   ├── SysEx.hpp                 # GM/GS/XG Reset、Hex 解析與二進位 .syx 讀寫
│   └── SequencerEngine.hpp       # 獨立 RT 執行緒排程引擎（含 Count-In 與節拍器閘門）
├── src/
│   ├── core/                     # 核心靜態函式庫 midiseq_core
│   ├── cli/main.cpp              # CLI 原型 midiseq_cli
│   └── gui/                      # Qt6 Widgets 工作站 midiseq_gui
│       ├── MainWindow.*
│       ├── HybridSynthsClient.*  # HybridSynths control.sock 非阻塞 IPC v1.1 客戶端
│       ├── TrackTimelineWidget.* # Tracks 16 軌時間軸、Markers 與 Clip Library
│       ├── BlockStudioWidget.*   # Block Studio（FX Rack + Editors + Block Pool）
│       ├── PianoRollWidget.*     # 強化版 Piano Roll（CC/PB 曲線與 Dummy-CC 刻度）
│       ├── TrackerEditorWidget.* # 純鍵盤 Tracker 編輯器
│       ├── EventListWidget.*     # Event List（含第 6 欄 FX Param 雙向編輯）
│       ├── SongOverviewWidget.*  # 導覽列縮圖與可視框
│       ├── GlobalAutomationWidget.* # Global Volume (%) 與 SVG Tempo 節點編輯
│       ├── ProcessorEditorDialog.*  # 12 款 FX 編輯視窗（含即時統計摘要）
│       ├── ProcessorHelpContent.hpp # FX 繁中說明文件內容
│       ├── ParamCcBindingUi.*    # 參數 [CC] 綁定標籤與設定對話框
│       ├── BlockCcMatrixDialog.* # Block Dummy-CC 總覽表
│       ├── BlockFilterUtil.hpp   # Tags / #tag 搜尋過濾工具
│       ├── SettingsWidget.*      # Settings 全域偏好分頁
│       ├── UiThemeManager.*      # 介面配色與暗幕透明度管理
│       ├── TooltipManager.*      # 全域 Tooltip 顯示秒數管理
│       ├── ScrollableToolbar.hpp
│       ├── MidiPortsDialog.*
│       └── UndoCommands.hpp
└── tests/
    ├── test_phase1.cpp           # ALSA 後端、RingBuffer、Tracker、節拍器與引擎測試
    ├── test_phase2.cpp           # 無損投影、12 款 FX（含 ChordOptimizer）、Dummy-CC 與 Stage 1-3 效能測試
    ├── test_phase5.cpp           # 無音色覆寫、JSON/UTF-8、SMF 與 .syx 節流批次測試
    ├── test_gui_phase3.cpp       # Tracks Timeline、Automation、Clone/Bake 與 SysEx GUI 測試
    └── test_gui_phase4.cpp       # Block Studio、FX Presets、Dummy-CC、ChordOptimizer 與 Tooltip 稽核
```

---

## 建置需求、編譯與打包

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

建立 Debian 安裝包：

```bash
./build_deb.sh
```

---

## 使用方式與快捷鍵

### Qt6 GUI 工作站

```bash
./build/midiseq_gui
```

* 啟動後自動嘗試連線 ALSA MIDI Out 至 **`HybridSynths / MIDI In`**；可於 **`ALSA Ports...`** 刷新裝置、切換目標，或點擊 **`Connect HybridSynths`** 自動啟動並獨佔連線。
* 搭配 `hybridsynths`（支援 `control.sock` IPC v1.1）：連線狀態下執行 **`Save Project` / `Save Project As`** 會自動 Dump 全機狀態存入 **`.msq.json`**（`"hybridsynths_state"`）；下次開啟該專案即自動啟動（`--no-autostart`）、精準還原 VST/DSP 狀態並獨佔連線。亦相容手動匯入 **`.syx`**（**`MIDI → Import .syx into Project (HybridSynths)...`**）。

#### 常用快捷鍵

| 視窗 | 快捷鍵 | 功能 |
| :--- | :--- | :--- |
| 全域 | `Space` | 播放 / 暫停（Tracks 播整曲，Blocks 播當前 Block） |
| 全域 | `Ctrl+Tab` / ``Ctrl+` `` | 切換 **Tracks** / **Blocks** 分頁 |
| 全域 | `Tab` + `方向鍵` / `W A S D` | 聚光燈單手切換子視窗 |
| 全域 | `Ctrl+Z` / `Ctrl+Shift+Z` | Undo / Redo（跨視角同步） |
| 全域 | `Ctrl+-` / `Ctrl+=` / `Ctrl+0` / `Ctrl+滾輪` | 縮小 / 放大 / 還原各子視窗 Zoom 或字型並自動記憶 |
| 全域 | `Keypad Home (7)` / `End (1)` | 跳至目前編輯器頭 / 尾 |
| Tracks / Blocks | `l` | 切換 Loop |
| Tracks | `c` | Clone Unique（支援多選 Block / Melody） |
| Tracks / Blocks | `r` | 切換 `Rec (Live)` |
| Tracks | `/` | 聚焦 Transport **`Marker`** 搜尋下拉選單（輸入關鍵字過濾、上下鍵選擇、`Enter` 跳躍） |
| Tracks (Bar 尺規) | `Enter` / 滑鼠雙擊 | 開啟兩列式就地 Marker 編輯器（名稱 / `Line` / 6 色調色盤）；`Shift+方向鍵` 框選跨全軌時間區間 |
| Tracks | `Keypad Ins` / `Del` | 還原 / 縮減選定 Clip 播放長度（最短 1 Bar） |
| Piano Roll / Tracker | `Z S X D C V G B H N J M` | 下八度音符輸入（Q2 統一鍵位） |
| Piano Roll / Tracker | `Q 2 W 3 E R 5 T 6 Y 7 U I` | 上八度音符輸入 |
| Piano Roll / Tracker | `[` / `]` | 切換輸入八度（Tracker 另支援 `F1`–`F7`） |
| Piano Roll | `Ctrl+C` | 記憶選取音符的長度供後續點擊 / `Ins` 套用 |
| Piano Roll | 數字鍵（+ `Enter`） | 游標停在音符開頭或選取時直接輸入最多兩位數設定長度 |
| Piano Roll | `Keypad -` / `+` | 游標停在音符開頭或 `Shift+方向鍵` 框選時調整 Velocity / CC / Pitch Bend |
| Block Pool | `d` / `n` / `Del` | 複製 / 重新命名 / 刪除 Block |
| FX Editor | `?` / `F1` | 開啟當前 FX 繁中功能與參數說明視窗 |
| Tracker | `` ` `` 或 `=` | 插入 `OFF`（裁切前音符長度） |
| Tracker | `Ctrl+Up / Down` | 微調 Delay（±10 ticks） |
| Tracker | `Alt+Up / Down` | 半音移調（配合 `Shift+Arrows` 選取範圍） |
| Tracker | `Delete` / `Backspace` | 清除儲存格 |

### CLI 工具 (`midiseq_cli`)

```bash
./build/midiseq_cli --list                                # 列出 ALSA MIDI Ports
./build/midiseq_cli --bpm 120                             # 自動連線 HybridSynths 並播放示範曲
./build/midiseq_cli --connect 128:0 --bpm 120             # 指定輸出至 FluidSynth 或其他裝置
./build/midiseq_cli --load song.msq.json                  # 載入專案（自動節流送出內嵌 SysEx）
./build/midiseq_cli --syx setup.syx --connect 128:0       # 播放前節流送出外部 .syx
./build/midiseq_cli --export-mid demo.mid                 # 匯出 SMF Type 1 MIDI 檔
./build/midiseq_cli --dump-tracker                        # 以 ASCII 檢視子元件與 Bake 後 Tracker 網格
./build/midiseq_cli --live-chord --live-arp --in 20:0     # 透過 MIDI 鍵盤即時觸發和弦與琶音
```

完整選項：`--list`、`--connect <c:p>`、`--in <c:p>`、`--bpm <val>`、`--duration <sec>`、`--no-clock`、`--thru`、`--dump-tracker`、`--live-chord`、`--live-arp`、`--load <file.msq.json>`、`--syx <file.syx>`、`--export-mid <out.mid>`、`--sysex-reset <gm|gs|xg>`。
