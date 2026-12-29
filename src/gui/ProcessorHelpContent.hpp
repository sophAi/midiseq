#pragma once

#include <QString>

#include <algorithm>
#include <string>

namespace midiseq::gui {

inline QString processorHelpTitle(const std::string& type_name) {
    if (type_name == "ScaleQuantizer") return QStringLiteral("Scale Quantizer（音階量化器）");
    if (type_name == "ChordGenerator") return QStringLiteral("Chord Generator（和弦產生器）");
    if (type_name == "Arpeggiator") return QStringLiteral("Arpeggiator（琶音器）");
    if (type_name == "ChordVariation") return QStringLiteral("Chord Variation（和弦指法與聲部變化）");
    if (type_name == "ChordOptimizer") return QStringLiteral("Chord Optimizer（全區塊和聲聲部最佳化器）");
    if (type_name == "ChordProgression") return QStringLiteral("Chord Progression（和弦進行產生器）");
    if (type_name == "DrumPattern") return QStringLiteral("Drum Pattern（鼓組節奏產生器）");
    if (type_name == "BasslineGenerator") return QStringLiteral("Bassline Generator（貝斯線產生器）");
    if (type_name == "RhythmComp") return QStringLiteral("Rhythm Comp / Gate（節奏伴奏／切分閘門）");
    if (type_name == "GrooveHumanizer") return QStringLiteral("Groove & Humanizer（律動與人性化）");
    if (type_name == "MidiModulator") return QStringLiteral("MIDI CC Modulator（CC 波形調變器）");
    if (type_name == "MidiNoteEcho") return QStringLiteral("MIDI Note Echo（音符延遲回音）");
    return QStringLiteral("MIDI Insert FX");
}

inline QString processorHelpHtml(const std::string& type_name, int body_font_px = 15) {
    const int body_px = std::clamp(body_font_px, 11, 28);
    const int h2_px = body_px + 4;
    const int h3_px = body_px + 1;
    const int ex_px = std::max(10, body_px - 2);
    const QString css = QStringLiteral(
        "<style>"
        "body { font-family: sans-serif; font-size: %1px; color: #20242a; line-height: 1.6; }"
        "h2 { margin: 0 0 8px 0; color: #0f4c81; font-size: %2px; border-bottom: 1px solid #cfd8e3; padding-bottom: 4px; }"
        "h3 { margin: 12px 0 5px 0; color: #1b4f72; font-size: %3px; }"
        "p { margin: 5px 0; }"
        "ul { margin: 4px 0 8px 20px; padding: 0; }"
        "li { margin: 3px 0; }"
        ".badge { background: #e6f2fa; color: #0f4c81; padding: 2px 7px; border-radius: 3px; font-weight: bold; }"
        ".gen { background: #e8f8f0; color: #196f3d; padding: 2px 7px; border-radius: 3px; font-weight: bold; }"
        ".ex { background: #f4f6f9; border-left: 3px solid #2e86c1; padding: 6px 10px; margin: 5px 0; font-family: monospace; font-size: %4px; }"
        "b.p { color: #154360; }"
        "</style>")
        .arg(body_px)
        .arg(h2_px)
        .arg(h3_px)
        .arg(ex_px);

    auto wrap = [&css](const QString& body) {
        return QStringLiteral("<html><head>%1</head><body>%2</body></html>").arg(css, body);
    };

    if (type_name == "ScaleQuantizer") {
        return wrap(QStringLiteral(
            "<h2>Scale Quantizer（音階量化器）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>將所有輸入的 MIDI 音符即時吸附到指定調性與音階內，消除離調音符。適合放在<b>效果鏈最尾端</b>作為安全網，或放在隨機／Echo／琶音之後修正音高。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform</span> 需要上游有音符（Block 本身的音符或前級 Generator 產生的音符）。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Follow Song Scale</b>：勾選時自動跟隨全域工具列的 <code>Key</code> 與 <code>Scale</code>，全曲轉調時不需逐個 Block 修改。</li>"
            "<li><b class='p'>Root Key</b>：手動根音（C–B）。僅在取消 Follow Song Scale 時生效。</li>"
            "<li><b class='p'>Scale</b>：目標音階模式（Chromatic、Major、Natural Minor、Harmonic Minor、Dorian、Mixolydian、Pentatonic Major/Minor、Blues）。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>MidiNoteEcho (Pitch Step +5) → ScaleQuantizer (Follow Song Scale)</div>"
            "<div class='ex'>Arpeggiator (Random) → ScaleQuantizer (Dorian)</div>"));
    }

    if (type_name == "ChordGenerator") {
        return wrap(QStringLiteral(
            "<h2>Chord Generator（和弦產生器）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>將每個單音（例如根音進行）擴展為完整和弦。通常串在 <b>ChordProgression 之後</b>，並接在 <b>ChordVariation / RhythmComp / Arpeggiator 之前</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform</span> 需要上游有根音或旋律單音。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Chord Quality</b>：和弦類型，涵蓋基礎三/七和弦、順階（Diatonic Triad / 7th / 9th / Add9），以及 Jazz / City Pop 常用延伸與替代和弦（Maj9、Min9、Dom9、Dom13、Min11、6/9、9sus4、m7b5、Dim7、7b9、7#9）。</li>"
            "<li><b class='p'>Follow Song Scale / Root Key / Scale</b>：順階和弦模式（Diatonic*）所依據的調性與音階。</li>"
            "<li><b class='p'>Inversion</b>：轉位偏移（-2 ~ +3），正值將最低音上移八度，負值將最高音下移八度。</li>"
            "<li><b class='p'>Drop-2 Voicing</b>：將由高到低第 2 個音降八度，瞬間產生爵士鋼琴／吉他的開闊排列。</li>"
            "<li><b class='p'>Octave Shift</b>：整體移調八度數（-3 ~ +3）。</li>"
            "<li><b class='p'>Strum (ticks)</b>：各和弦音之間的撥弦延遲（0 = 齊奏，960 ticks = 1 拍）。</li>"
            "<li><b class='p'>Strum Down</b>：勾選時改由高音往低音依序掃弦。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>City Pop：ChordProgression (City Pop) → ChordGenerator (Diatonic 9th) → ChordVariation (RootlessA) → RhythmComp</div>"
            "<div class='ex'>Jazz：ChordProgression (Jazz 2-5-1) → ChordGenerator (Diatonic 7th) → ChordVariation (Drop2)</div>"));
    }

    if (type_name == "Arpeggiator") {
        return wrap(QStringLiteral(
            "<h2>Arpeggiator（琶音器）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>將按住的音符或和弦拆解為連續節奏型態，並支援 16 步遮罩打造切分琶音。適合放在 <b>ChordGenerator / ChordVariation 之後</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform</span> 需要上游音符或和弦。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Mode</b>：音符排列方式（Up / Down / Up-Down / Down-Up / Order Played / Random / Chord Pulse）。</li>"
            "<li><b class='p'>Rate</b>：每一步的時值（如 1/8、1/16、1/16T 等）。</li>"
            "<li><b class='p'>Octaves</b>：跨八度範圍（1–4）。</li>"
            "<li><b class='p'>Gate</b>：音長相對於步長的比例（5–100%），數值越小越短促（Staccato）。</li>"
            "<li><b class='p'>Latch Notes</b>：保持輸入音符直至收到新的和弦。</li>"
            "<li><b class='p'>Velocity</b>：固定輸出響度（設為 0 / Input 則保留原本輸入響度）。</li>"
            "<li><b class='p'>Random Seed</b>：Random 模式的可重現隨機種子。</li>"
            "<li><b class='p'>16-Step Rhythm Mask</b>：勾選的步數才發聲，取消則休止，可塑形切分節奏。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>ChordProgression → ChordGenerator (Maj9) → Arpeggiator (UpDown, 1/16, Mask 切分) → MidiNoteEcho</div>"));
    }

    if (type_name == "ChordVariation") {
        return wrap(QStringLiteral(
            "<h2>Chord Variation（和弦指法與聲部變化）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>在<b>不改變和弦功能</b>的前提下，自動重排指法、把位、開放度與平滑聲部連接（Voice Leading），讓鍵盤與吉他伴奏聽起來更自然。放在 <b>ChordGenerator 之後</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform</span> 需要上游有和弦群組（同一時間窗內的音符）。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Voicing Style</b>：指法風格，含 Close、Open、Drop2、Drop3、Drop2&amp;4、Spread、Shell（根+3+7）、Guitar（把位模擬）、<b>RootlessA / RootlessB</b>（爵士無根音 Bill Evans 指法）與 <b>Quartal</b>（四度堆疊現代爵士和聲）。</li>"
            "<li><b class='p'>Voice Leading</b>：與前一個和弦的銜接規則（平滑最小移動 SmoothAll 等）。</li>"
            "<li><b class='p'>Variation</b>：自動變化模式（固定／交替／循環／隨機指法）。</li>"
            "<li><b class='p'>Inversion Offset</b>：額外轉位偏移。</li>"
            "<li><b class='p'>Pitch Range</b>：限制輸出最高/最低音域（MIDI 音高），避免跑太低渾濁或太高刺耳。</li>"
            "<li><b class='p'>Guitar Frets</b>：吉他指法模式時的把位琴格範圍。</li>"
            "<li><b class='p'>Cluster Window (t)</b>：視為「同一個和弦」的最大時間誤差（ticks）；若上游已有 Strum 延遲可調大。</li>"
            "<li><b class='p'>Strum (ticks) / Strum Down</b>：重排指法後重新套用的掃弦時間與方向。</li>"
            "<li><b class='p'>Random Seed</b>：隨機變化模式使用的固定種子。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>Jazz Piano：ChordProgression (Jazz) → ChordGenerator (Diatonic 7th) → ChordVariation (RootlessA + SmoothAll) → RhythmComp (Jazz Comp)</div>"));
    }

    if (type_name == "ChordProgression") {
        return wrap(QStringLiteral(
            "<h2>Chord Progression（和弦進行產生器）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>產生一串和弦根音（或依據輸入觸發），作為整條和聲 FX 鏈的起點。通常放在<b>訊號鏈第 1 格</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='gen'>Generator</span> <b>AutoGrid 模式</b>在<b>完全空白的 Block</b> 也能直接產生進行；<b>Step 模式</b>則需上游觸發音符逐格推進。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Source</b>：進行來源（Preset 預設進行 / Custom 自訂級數 / Markov 機率生成）。</li>"
            "<li><b class='p'>Trigger Mode</b>：AutoGrid（依 Chord Rate 自動按小節推進）或 Step（每收到音符才換下一個和弦）。</li>"
            "<li><b class='p'>Preset</b>：20 組跨曲風預設（Pop、Jazz 2-5-1、City Pop、Funk、R&amp;B、Electronica 等）。</li>"
            "<li><b class='p'>Custom Degrees</b>：自訂羅馬數字級數，例如 <code>ii V I vi</code> 或 <code>IV V iii vi</code>，右側 Preview 可即時預覽。</li>"
            "<li><b class='p'>Follow Song Scale / Root Key / Scale</b>：級數所對應的調性與音階。</li>"
            "<li><b class='p'>Chord Rate</b>：每個和弦持續的拍數／小節長度。</li>"
            "<li><b class='p'>Gate / Velocity</b>：根音時值比例與響度。</li>"
            "<li><b class='p'>Base Octave</b>：根音基準八度。</li>"
            "<li><b class='p'>Markov Steps / Random Seed</b>：Markov 模式的步數長度與隨機種子。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>空白 Block → ChordProgression (AutoGrid) → ChordGenerator → ChordVariation → RhythmComp</div>"));
    }

    if (type_name == "DrumPattern") {
        return wrap(QStringLiteral(
            "<h2>Drum Pattern（鼓組節奏產生器）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>生成 6 軌 GM 鼓組節奏（Kick / Snare / Closed HH / Open HH / Ride/Perc / Crash），支援曲風權重 Preset、Euclidean 歐幾里得節奏與 6×16 自訂矩陣。通常<b>獨立放在單一鼓組 Block</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='gen'>Generator</span> 空白 Block 即可直接運作；輸出預設送往 MIDI Ch 10。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Source &amp; Feel</b>：選擇 Preset（12 組曲風）、Euclidean（2–32 步多拍節奏）或 Custom（自訂 6×16 網格）；可調 Time Feel（16 步 / 12 步三連音）、Density、Swing 與 <b class='p'>Ch 10</b>（強制 GM 鼓組頻道）。</li>"
            "<li><b class='p'>Fill, Physics &amp; Humanize</b>：Auto Fill 過門頻率、<b class='p'>Crash</b>（樂句開頭鈸）、<b class='p'>Choke</b>（閉合 Hi-Hat 自動截斷開鈸殘響）與人性化微偏/力度變化。</li>"
            "<li><b class='p'>Euclidean Rhythm</b>：依各鼓聲部獨立設定步數（2–32）、擊打數（Hits）與旋轉（Rotation），輕鬆做出交錯律動。</li>"
            "<li><b class='p'>Pattern Grid</b>：點擊方格可直接修改（自動複製為 Custom 模式）；另有複製到 Custom 與清除按鈕。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>鼓組 Block (Ch 10) → DrumPattern (Funk / Jazz Swing / Acid Techno) → GrooveHumanizer</div>"));
    }

    if (type_name == "BasslineGenerator") {
        return wrap(QStringLiteral(
            "<h2>Bassline Generator（貝斯線產生器）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>根據上游和弦（辨識根音、三音、五音與七音）生成具備風格特色的貝斯線，支援滑音（Slide）與幽靈音（Ghost）。常串在 <b>ChordProgression 之後</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform / Generator</span> 建議搭配上游和弦或根音（如 ChordProgression 或手繪和弦）；若無輸入則退回使用指定 Key/Scale 根音。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Source / Preset</b>：8 組曲風預設（Jazz Walking、City Pop Octave、Funk 16th Ghost、Electronica Acid 303 等）或 Custom 自訂 16 步模式。</li>"
            "<li><b class='p'>Follow Song Key/Scale / Key / Scale</b>：經過音與導音吸附使用的調性。</li>"
            "<li><b class='p'>Octave / Range</b>：整體八度位移與最低／最高音域夾限（MIDI 音高）。</li>"
            "<li><b class='p'>Density</b>：非核心拍點的發聲密度百分比。</li>"
            "<li><b class='p'>Oct Jump</b>：隨機跳八度的機率（City Pop / Disco 核心參數）。</li>"
            "<li><b class='p'>Approach</b>：在換和弦前插入半音／順階經過音（Walking Bass 靈魂）。</li>"
            "<li><b class='p'>Ghost</b>：插入低力度幽靈音提升 Funk 切分感。</li>"
            "<li><b class='p'>Slide</b>：延長音符使其與下一音重疊，觸發單音合成器（如 303）滑音。</li>"
            "<li><b class='p'>Gate / Swing / Vel / Acc / Seed</b>：音長比例、搖擺度、一般力度／重音力度與隨機種子。</li>"
            "<li><b class='p'>Pattern Grid</b>：2×16 步驟格（上列 Mode：休止/普通/滑音/幽靈；下列 Role：根音/3/5/7/8 度或經過音）。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>Jazz Walking：ChordProgression (Jazz 2-5-1) → BasslineGenerator (Jazz Walking) → GrooveHumanizer</div>"
            "<div class='ex'>Acid 303：ChordProgression → BasslineGenerator (Electronica Acid 303, Slide 65%) → MidiModulator (CC74)</div>"));
    }

    if (type_name == "RhythmComp") {
        return wrap(QStringLiteral(
            "<h2>Rhythm Comp / Gate（節奏伴奏／切分閘門）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>將長音和弦切片成有切分、強弱、連音（Tie）、高低音部拆分與掃弦的伴奏型態。串在 <b>ChordGenerator / ChordVariation 之後</b>、<b>GrooveHumanizer 之前</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform</span> 需要上游輸入長音和弦或音符。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Source / Preset</b>：8 組曲風伴奏型態（Jazz Charleston、City Pop EP、Funk Scratch、House Stab 等）或 Custom。</li>"
            "<li><b class='p'>Time Feel</b>：16 步直拍、12 步三連音 Feel 或 8 步八分音符 Feel。</li>"
            "<li><b class='p'>Voicing Split</b>：可決定每次擊打要彈奏全部和弦音、僅低音、僅高音，或高低音交替（模擬鋼琴左右手對話）。</li>"
            "<li><b class='p'>Strum Mode / Strum Delay</b>：掃弦方向（Off / Up / Down / Alternate）與音符間微延遲 ticks。</li>"
            "<li><b class='p'>Density / Gate</b>：觸發密度與切片後的音長比例。</li>"
            "<li><b class='p'>Ghost Vel / Accent Boost</b>：弱拍幽靈音力度與重拍加力值。</li>"
            "<li><b class='p'>Swing / Seed</b>：搖擺程度與隨機種子。</li>"
            "<li><b class='p'>Comp / Gate Steps</b>：點擊單步切換 Rest / Normal / Accent / Tie（連音延續不重打）/ Low / High。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>Funk Guitar：ChordProgression → ChordGenerator (Dom9) → ChordVariation (Guitar) → RhythmComp (Funk Scratch)</div>"));
    }

    if (type_name == "GrooveHumanizer") {
        return wrap(QStringLiteral(
            "<h2>Groove &amp; Humanizer（律動與人性化）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>對音符施加搖擺（Swing）、拍點微後拖（Pocket Lay-back）、力度強弱曲線與可控隨機誤差，消除機器感。通常放在<b>音符產生 FX 之後（效果鏈偏後端）</b>。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform</span> 需要上游有音符（任何靜態音符或 Generator 輸出皆可）。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Swing Grid / Swing</b>：選擇以 1/8 或 1/16 為基準，並設定搖擺百分比（50% 為直拍，約 60–66% 為爵士／Funk 搖擺感）。</li>"
            "<li><b class='p'>Pocket Lay-back</b>：將整體音符微微向後拖移 ticks（只往後推不吃掉開頭），營造 Neo-Soul / Hip-Hop 鬆弛感。</li>"
            "<li><b class='p'>Accent Curve / Accent Depth</b>：依拍點套用力道強調曲線（如反拍重音、2/4 拍 Backbeat）與作用強度。</li>"
            "<li><b class='p'>Humanize Timing / Velocity</b>：時間與力度的隨機微抖動幅度。</li>"
            "<li><b class='p'>Preserve Chords</b>：勾選時同一個和弦內的音符共用同一份時間偏移，避免和弦被隨機打散。</li>"
            "<li><b class='p'>Seed</b>：可重現的隨機種子（點選旁側 Roll 可快速換一組手感）。</li>"
            "<li><b class='p'>Quick Presets</b>：一鍵套用 Jazz Swing、Funk Pocket、Neo-Soul 等常用手感。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>任何 Drum / Bass / RhythmComp Block 尾端 → GrooveHumanizer</div>"));
    }

    if (type_name == "MidiModulator") {
        return wrap(QStringLiteral(
            "<h2>MIDI CC Modulator（CC 波形調變器）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>依同步波形自動輸出連續 MIDI CC 控制訊息（如 CC11 Sidechain 抽吸、CC74 濾波掃頻、CC1 顫音、CC10 左右聲像搖擺）。可放在<b>效果鏈任一位置</b>（與音符並行輸出 CC，執行 Bake 時會合併進 Block）。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='gen'>Generator</span> <b>Always</b> 模式下空白 Block 也能輸出 CC；<b>WhileNotesHeld</b> 模式則僅在有音符按住期間輸出。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Target CC</b>：可選常見預設（CC11 Expression、CC74 Cutoff、CC1 Mod、CC10 Pan 等）或直接指定 CC 0–127。</li>"
            "<li><b class='p'>Waveform</b>：7 種波形（Sine / Triangle / Saw / RampUp / Square / SidechainPump / Step16）；在 <b>Step16</b> 模式下可直接於上方預覽視窗拖曳 16 根柱子手繪步進。</li>"
            "<li><b class='p'>Trigger</b>：Always（持續週期循環）或 WhileNotesHeld（音符觸發期間）。</li>"
            "<li><b class='p'>Rate</b>：單一波形週期的長度（如 1/4、1/2、1 Bar、2 Bars、4 Bars）。</li>"
            "<li><b class='p'>Range (Min / Max)</b>：輸出 CC 值的上下限（0–127）。</li>"
            "<li><b class='p'>Curve</b>：彎曲張力（負值慢起、正值快起，調整 Sidechain 抽吸或濾波曲線手感）。</li>"
            "<li><b class='p'>Phase</b>：初始相位角度（0–359°）。</li>"
            "<li><b class='p'>Res / Thin</b>：採樣解析度與最小變化門檻（Min Delta），避免產生過多冗餘 CC 塞滿 MIDI 介面。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>EDM Sidechain Pad：Pad Block → MidiModulator (CC11, SidechainPump, 1/4)</div>"
            "<div class='ex'>Trance Gate / Filter：Chord → MidiModulator (CC74, Step16)</div>"));
    }

    if (type_name == "MidiNoteEcho") {
        return wrap(QStringLiteral(
            "<h2>MIDI Note Echo（音符延遲回音）</h2>"
            "<h3>1. 核心功能與建議位置</h3>"
            "<p>類似 Audio Delay 但直接生成真實 MIDI 音符回音，可逐次衰減力度、縮放音長、逐次移調（Shimmer 八度／五度回音）並可吸附調性。建議放在<b>琶音或旋律 FX 之後</b>、<b>ScaleQuantizer 之前</b>（或開啟內建量化）。</p>"
            "<h3>2. 輸入前提</h3>"
            "<p><span class='badge'>Transform</span> 需要上游有音符才會觸發回音。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Delay Time</b>：每一次回音的延遲拍點（1/8、1/8D、1/16、1/16T 等）。</li>"
            "<li><b class='p'>Repeats</b>：重複回音次數。</li>"
            "<li><b class='p'>Vel Decay</b>：每次回音相對於前一次的力度衰減比例（%）。</li>"
            "<li><b class='p'>Gate Scale</b>：每次回音的音長縮放比例（%）。</li>"
            "<li><b class='p'>Pitch Step</b>：每次回音的半音移調差（例如 <code>+12</code> 為 Shimmer 高八度回音，<code>+7</code> 為五度回音）。</li>"
            "<li><b class='p'>Dry Through</b>：取消勾選時僅輸出回音（Wet Only），可做出反向／律動延遲效果。</li>"
            "<li><b class='p'>Quantize Echo Pitch to Scale</b>：移調後的回音自動吸附到目標音階，避免離調。</li>"
            "<li><b class='p'>Follow Song Key/Scale / Key / Scale</b>：回音量化所使用的調性。</li>"
            "<li><b class='p'>Probability / Swing / Seed</b>：回音觸發機率（營造 Dub 稀疏隨機感）、偶數次搖擺與隨機種子。</li>"
            "</ul>"
            "<h3>4. 實戰串接範例</h3>"
            "<div class='ex'>Dub Chord：RhythmComp (House Stab) → MidiNoteEcho (1/8D, Decay 65%, Prob 80%)</div>"
            "<div class='ex'>Shimmer Arp：Arpeggiator → MidiNoteEcho (Pitch Step +12, Quantize Scale)</div>"));
    }

    if (type_name == "ChordOptimizer") {
        return wrap(QStringLiteral(
            "<h2>Chord Optimizer（全區塊和聲聲部最佳化器）</h2>"
            "<h3>1. 核心功能與與 Chord Variation 的差異</h3>"
            "<p>不同於只看「前一個和弦」的 <b>Chord Variation</b>，<b>Chord Optimizer</b> 會一次讀取<b>整個 Block 所有和弦</b>（包含前瞻未來和弦與尾接頭循環），使用 <b>Viterbi / Cyclic-DP 全域動態規劃</b>找出聲部移動最小、最自然好聽的轉位與 Open/Close/Drop-2/Drop-3/Piano Split 配置。所有和弦均嚴格保留原本的 Pitch Class，不改錯和聲功能；單音旋律則原樣通過。</p>"
            "<h3>2. 建議串接位置</h3>"
            "<p><span class='badge'>Block-Pass Transform</span> 建議放在 <b>ChordGenerator 之後</b>（或直接套在手寫和弦 Block 上），並放在 <b>RhythmComp / GrooveHumanizer 之前</b>。</p>"
            "<h3>3. 參數逐項說明</h3>"
            "<ul>"
            "<li><b class='p'>Style Preset</b>：一鍵套用五種常用編曲設定（<b>Balanced Pop</b>、<b>Jazz Smooth</b>、<b>Open Cinematic</b>、<b>Tight Comp</b>、<b>Piano Ballad</b>）。手動微調參數會自動切為 <b>Custom</b>。</li>"
            "<li><b class='p'>Voicing Pool</b>：候選排列池。<b>Auto Mix</b> 會同時混搭 Close / Open / Drop-2 / Drop-3 / Piano Split 交給最佳化器挑選；亦可鎖定單一排列風格。</li>"
            "<li><b class='p'>Bass Strategy</b>：<b>Keep Root Bass</b>（預設，鎖定最低音維持原根音）、<b>Smooth Slash</b>（允許轉位形成順階 Bass Line）、<b>Free Inversion</b>（全聲部自由轉位以求最小移動）。</li>"
            "<li><b class='p'>Pitch Range (Min / Max) &amp; Target Center</b>：輸出音域上下限與理想中心音高（避免聲部漂移）。</li>"
            "<li><b class='p'>Openness (%)</b>：0% 偏向密集 Close，100% 偏向開闊 Open / Spread。</li>"
            "<li><b class='p'>Common-Tone (%)</b>：提高共同音保留與級進移動的權重。</li>"
            "<li><b class='p'>Top Contour</b>：高音聲部旋律輪廓目標（<b>Smooth</b> 平滑、<b>Arch</b> 前升後降拱形、<b>Ascending</b> 漸升推張力、<b>Descending</b> 漸降收斂）。</li>"
            "<li><b class='p'>Loop-Aware</b>：啟用 Cyclic DP 讓最後一個和弦接回第一個和弦也平順無突兀跳音。</li>"
            "<li><b class='p'>Low-Interval Guard</b>：低音音程下限防渾濁保護（自動避開低音區緊密的三度／二度）。</li>"
            "<li><b class='p'>Keep Top Melody</b>：鎖定每個和弦最高音（主旋律）不動，僅最佳化下方伴奏聲部。</li>"
            "<li><b class='p'>Cluster Window (t)</b>：將起點時間差在此 tick 內的音符視為同一個和弦切片。</li>"
            "</ul>"
            "<h3>4. 診斷摘要與實戰範例</h3>"
            "<p>視窗底部會即時顯示 <b>Analyzed N chords | Voice motion: X → Y st</b> 與共同音數／平均跨距，方便直觀比較不同設定的平滑程度。</p>"
            "<div class='ex'>Pop 鋼琴：ChordProgression (Pop) → ChordGenerator (7th) → ChordOptimizer (Balanced Pop) → Groove</div>"
            "<div class='ex'>抒情鋼琴：ChordProgression (vi-IV-I-V) → ChordGenerator (Add9) → ChordOptimizer (Piano Ballad)</div>"
            "<div class='ex'>爵士伴奏：ChordProgression (ii-V-I-vi) → ChordGenerator (9th) → ChordOptimizer (Jazz Smooth) → RhythmComp (Charleston)</div>"
            "<div class='ex'>電影弦樂：ChordProgression (Epic Minor) → ChordGenerator (7th) → ChordOptimizer (Open Cinematic) → Modulator (CC11)</div>"));
    }

    return wrap(QStringLiteral(
        "<h2>MIDI Insert FX Guide</h2>"
        "<p>請先在 <b>MIDI Insert FX Rack</b> 選擇一個有效的處理器插槽，按右上角 <b>?</b> 或 <b>F1</b> 即可查看該 FX 的功能與參數詳解。</p>"));
}

}  // namespace midiseq::gui
