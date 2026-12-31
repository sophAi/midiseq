#include "BlockStudioWidget.hpp"

#include "BlockCcMatrixDialog.hpp"
#include "BlockFilterUtil.hpp"
#include "EventListWidget.hpp"
#include "PianoRollWidget.hpp"
#include "ProcessorEditorDialog.hpp"
#include "ScrollableToolbar.hpp"
#include "TrackerEditorWidget.hpp"
#include "UiThemeManager.hpp"
#include "UndoCommands.hpp"
#include "midiseq/MidiProcessor.hpp"
#include "midiseq/ProjectSerializer.hpp"

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace midiseq::gui {

namespace {

enum PoolFilter {
    FilterAll = 0,
    FilterAlgorithmic,
    FilterStatic,
    FilterUnused,
};

std::unique_ptr<IMidiProcessor> createProcessorByType(const QString& type_name,
                                                      const Song& song) {
    if (type_name == QStringLiteral("ScaleQuantizer")) {
        ScaleQuantizerParams p;
        p.follow_song_scale = true;
        p.root_key = song.root_key;
        p.scale = song.scale;
        return std::make_unique<ScaleQuantizerProcessor>(p);
    }
    if (type_name == QStringLiteral("ChordProgression")) {
        ChordProgressionParams p;
        p.source = ProgressionSource::Preset;
        p.trigger_mode = ProgressionTriggerMode::AutoGrid;
        p.preset = ProgressionPreset::PopAxis;
        p.follow_song_scale = true;
        p.root_key = song.root_key;
        p.scale = song.scale;
        p.chord_ticks = kPPQ * 4;
        p.base_octave = 3;
        p.velocity = 90;
        return std::make_unique<ChordProgressionProcessor>(p);
    }
    if (type_name == QStringLiteral("DrumPattern")) {
        DrumPatternParams p;
        return std::make_unique<DrumPatternProcessor>(p);
    }
    if (type_name == QStringLiteral("BasslineGenerator")) {
        BasslineParams p;
        p.follow_song_scale = true;
        p.root_key = song.root_key;
        p.scale = song.scale;
        return std::make_unique<BasslineProcessor>(p);
    }
    if (type_name == QStringLiteral("RhythmComp")) {
        RhythmCompParams p;
        return std::make_unique<RhythmCompProcessor>(p);
    }
    if (type_name == QStringLiteral("GrooveHumanizer")) {
        GrooveHumanizerParams p;
        return std::make_unique<GrooveHumanizerProcessor>(p);
    }
    if (type_name == QStringLiteral("MidiModulator")) {
        MidiModulatorParams p;
        return std::make_unique<MidiModulatorProcessor>(p);
    }
    if (type_name == QStringLiteral("MidiNoteEcho")) {
        MidiNoteEchoParams p;
        return std::make_unique<MidiNoteEchoProcessor>(p);
    }
    if (type_name == QStringLiteral("ChordGenerator")) {
        ChordParams p;
        p.quality = ChordQuality::Diatonic7th;
        p.follow_song_scale = true;
        p.root_key = song.root_key;
        p.scale = song.scale;
        return std::make_unique<ChordGeneratorProcessor>(p);
    }
    if (type_name == QStringLiteral("ChordVariation")) {
        ChordVariationParams p;
        p.style = VoicingStyle::Drop2;
        p.voice_leading = VoiceLeadingMode::SmoothAll;
        p.min_pitch = 48;
        p.max_pitch = 79;
        p.cluster_window_ticks = 10;
        return std::make_unique<ChordVariationProcessor>(p);
    }
    if (type_name == QStringLiteral("ChordOptimizer")) {
        ChordOptimizerParams p = ChordOptimizerProcessor::presetParams(ChordOptPreset::BalancedPop);
        return std::make_unique<ChordOptimizerProcessor>(p);
    }
    if (type_name == QStringLiteral("Arpeggiator")) {
        ArpParams p;
        p.mode = ArpMode::UpDown;
        p.step_ticks = kPPQ / 4;
        p.octaves = 2;
        p.gate = 0.7;
        p.step_mask = 0xFFFF;
        return std::make_unique<ArpeggiatorProcessor>(p);
    }
    return nullptr;
}

int findComboData(QComboBox* combo, int val, int fallback = 0) {
    const int idx = combo->findData(val);
    return (idx >= 0) ? idx : fallback;
}

std::optional<QString>& fxPresetDirOverride() {
    static std::optional<QString> s_override;
    return s_override;
}

QString sanitizePresetFileStem(const QString& raw) {
    QString s = raw.trimmed();
    s.replace(QRegularExpression(QStringLiteral(R"([\\/:*?"<>|]+)")), QStringLiteral("_"));
    s.replace(QRegularExpression(QStringLiteral(R"(\s+)")), QStringLiteral("_"));
    while (s.contains(QStringLiteral("__"))) {
        s.replace(QStringLiteral("__"), QStringLiteral("_"));
    }
    s.remove(QRegularExpression(QStringLiteral(R"(^[._]+|[._]+$)")));
    if (s.isEmpty()) {
        s = QStringLiteral("preset");
    }
    return s;
}

struct FxPresetFileEntry {
    QString display_name;
    QString file_path;
};

void scanFxPresetFolder(const QDir& dir,
                        const QString& rel_prefix,
                        int depth,
                        std::map<QString, std::vector<FxPresetFileEntry>>& grouped) {
    if (!dir.exists() || depth > 2) {
        return;
    }
    const QFileInfoList files = dir.entryInfoList(
        QStringList{QStringLiteral("*.mfx.json")}, QDir::Files | QDir::Readable, QDir::Name);
    for (const QFileInfo& fi : files) {
        QString stem = fi.fileName();
        if (stem.endsWith(QStringLiteral(".mfx.json"), Qt::CaseInsensitive)) {
            stem.chop(9);
        }
        FxPresetFileEntry entry;
        entry.display_name = stem.replace(QLatin1Char('_'), QLatin1Char(' '));
        entry.file_path = fi.absoluteFilePath();
        grouped[rel_prefix].push_back(std::move(entry));
    }
    if (depth < 2) {
        const QFileInfoList subdirs = dir.entryInfoList(
            QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable, QDir::Name);
        for (const QFileInfo& sfi : subdirs) {
            const QString sub_rel = rel_prefix.isEmpty()
                                        ? sfi.fileName()
                                        : (rel_prefix + QLatin1Char('/') + sfi.fileName());
            scanFxPresetFolder(QDir(sfi.absoluteFilePath()), sub_rel, depth + 1, grouped);
        }
    }
}

void populatePresetMenuHierarchy(
    QMenu* menu,
    const std::map<QString, std::vector<FxPresetFileEntry>>& grouped,
    const std::function<void(const QString&)>& on_pick) {
    if (grouped.empty()) {
        QAction* empty_act = menu->addAction(QStringLiteral("(No .mfx.json presets found)"));
        empty_act->setEnabled(false);
        return;
    }
    std::map<QString, QMenu*> submenus;
    for (const auto& [rel_cat, entries] : grouped) {
        QMenu* target = menu;
        if (!rel_cat.isEmpty()) {
            const QStringList parts = rel_cat.split(QLatin1Char('/'), Qt::SkipEmptyParts);
            QString accum;
            for (const QString& part : parts) {
                accum = accum.isEmpty() ? part : (accum + QLatin1Char('/') + part);
                auto it = submenus.find(accum);
                if (it == submenus.end()) {
                    QMenu* sub = target->addMenu(part);
                    submenus.emplace(accum, sub);
                    target = sub;
                } else {
                    target = it->second;
                }
            }
        }
        for (const auto& entry : entries) {
            QAction* act = target->addAction(entry.display_name);
            act->setToolTip(entry.file_path);
            const QString path = entry.file_path;
            QObject::connect(act, &QAction::triggered, menu, [on_pick, path] {
                on_pick(path);
            });
        }
    }
}

}  // namespace

// Lightweight focus border wrapper (avoids runtime setStyleSheet() repolishing)
class StudioFocusFrame : public QWidget {
public:
    explicit StudioFocusFrame(QWidget* parent = nullptr) : QWidget(parent) {
        layout_ = new QVBoxLayout(this);
        layout_->setContentsMargins(2, 2, 2, 2);
        layout_->setSpacing(0);
        connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
                this, [this] { update(); });
    }

    void setChildWidget(QWidget* child) {
        layout_->addWidget(child, 1);
    }

    void setFocused(bool focused) {
        if (focused_ != focused) {
            focused_ = focused;
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const auto& theme = UiThemeManager::instance();
        p.fillRect(rect(), focused_ ? theme.focusAccentColor() : theme.inactiveFrameColor());
    }

private:
    QVBoxLayout* layout_ = nullptr;
    bool focused_ = false;
};

BlockStudioWidget::BlockStudioWidget(Song& song,
                                     QUndoStack* undo_stack,
                                     BlockEditedCallback on_block_edited,
                                     QWidget* parent)
    : QWidget(parent),
      song_(song),
      undo_stack_(undo_stack),
      on_block_edited_(std::move(on_block_edited)) {
    last_audition_gm_program_.fill(-1);
    buildUi();
    fx_editor_ = new ProcessorEditorDialog(
        song_, undo_stack_,
        [this](const QString& bid) { notifyBlockMutated(bid); },
        this);
    cc_matrix_dialog_ = new BlockCcMatrixDialog(
        song_, undo_stack_,
        [this](const QString& bid) { notifyBlockMutated(bid); },
        this);
    connect(cc_matrix_dialog_, &BlockCcMatrixDialog::editBindingRequested,
            this, [this](size_t stage_idx, const QString& param_id) {
                if (fx_editor_ && !selected_block_id_.isEmpty()) {
                    fx_editor_->openForProcessor(selected_block_id_, stage_idx);
                    fx_editor_->show();
                    fx_editor_->raise();
                    fx_editor_->openCcBindingEditorForStage(stage_idx, param_id);
                }
            });
    connect(cc_matrix_dialog_, &BlockCcMatrixDialog::selectCcLaneRequested,
            this, [this](uint8_t cc_num) {
                if (editor_tabs_) {
                    editor_tabs_->setCurrentIndex(0);  // Piano Roll
                }
                if (piano_roll_) {
                    piano_roll_->selectCcLane(cc_num);
                }
            });
    refreshAll();
    if (qApp) {
        qApp->installEventFilter(this);
    }
    updateFocusVisuals();
}

BlockStudioWidget::~BlockStudioWidget() {
    destroying_ = true;
    if (qApp) {
        qApp->removeEventFilter(this);
    }
}

void BlockStudioWidget::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(5);
    root->addWidget(splitter_, 1);

    // =======================================================================
    // Left Pane: Block Pool
    // =======================================================================
    left_pane_ = new QWidget(splitter_);
    left_pane_->setMinimumWidth(160);
    auto* left_pane = left_pane_;
    auto* left_layout = new QVBoxLayout(left_pane);
    left_layout->setContentsMargins(2, 2, 2, 2);
    left_layout->setSpacing(4);

    auto* pool_hdr = new QHBoxLayout();
    auto* pool_title = new QLabel(QStringLiteral("Block Pool"), left_pane);
    pool_title->setStyleSheet(QStringLiteral("font-weight: bold;"));
    pool_hdr->addWidget(pool_title);
    pool_hdr->addStretch(1);
    left_layout->addLayout(pool_hdr);

    search_edit_ = new QLineEdit(left_pane);
    search_edit_->setPlaceholderText(QStringLiteral("Search ID, name, desc, #tag..."));
    search_edit_->setClearButtonEnabled(true);
    search_edit_->setToolTip(QStringLiteral("Filter Block Pool by ID, name, description, or #tag (space-separated AND)"));
    left_layout->addWidget(search_edit_);

    auto* filter_row = new QHBoxLayout();
    filter_row->setSpacing(4);
    filter_combo_ = new QComboBox(left_pane);
    filter_combo_->addItem(QStringLiteral("All Blocks"), FilterAll);
    filter_combo_->addItem(QStringLiteral("Algorithmic [Alg]"), FilterAlgorithmic);
    filter_combo_->addItem(QStringLiteral("Static Only"), FilterStatic);
    filter_combo_->addItem(QStringLiteral("Unused"), FilterUnused);
    filter_combo_->setToolTip(QStringLiteral("Filter Block Pool by category"));
    tag_filter_combo_ = new QComboBox(left_pane);
    tag_filter_combo_->setObjectName(QStringLiteral("blockPoolTagFilterCombo"));
    tag_filter_combo_->addItem(QStringLiteral("Tag: All"), QString());
    tag_filter_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    tag_filter_combo_->setMinimumWidth(84);
    tag_filter_combo_->setToolTip(QStringLiteral("Filter Block Pool by a specific tag"));
    filter_row->addWidget(filter_combo_, 1);
    filter_row->addWidget(tag_filter_combo_, 1);
    left_layout->addLayout(filter_row);

    auto* pool_btns1 = new QHBoxLayout();
    auto* new_btn = new QPushButton(QStringLiteral("+ New"), left_pane);
    new_btn->setToolTip(QStringLiteral("Create a new empty Block in the Block Pool"));
    pool_up_btn_ = new QPushButton(QStringLiteral("\u25B2"), left_pane);
    pool_up_btn_->setObjectName(QStringLiteral("blockPoolMoveUpBtn"));
    {
        const int min_w = pool_up_btn_->fontMetrics().horizontalAdvance(pool_up_btn_->text()) + 16;
        pool_up_btn_->setMinimumWidth(min_w);
        pool_up_btn_->setMaximumWidth(std::max(32, min_w));
    }
    pool_up_btn_->setToolTip(QStringLiteral("Move selected Block up in order (synced with Clip Library)"));
    pool_down_btn_ = new QPushButton(QStringLiteral("\u25BC"), left_pane);
    pool_down_btn_->setObjectName(QStringLiteral("blockPoolMoveDownBtn"));
    {
        const int min_w = pool_down_btn_->fontMetrics().horizontalAdvance(pool_down_btn_->text()) + 16;
        pool_down_btn_->setMinimumWidth(min_w);
        pool_down_btn_->setMaximumWidth(std::max(32, min_w));
    }
    pool_down_btn_->setToolTip(QStringLiteral("Move selected Block down in order (synced with Clip Library)"));
    pool_btns1->addWidget(new_btn, 1);
    pool_btns1->addWidget(pool_up_btn_);
    pool_btns1->addWidget(pool_down_btn_);
    left_layout->addLayout(pool_btns1);

    auto* pool_btns2 = new QHBoxLayout();
    purge_btn_ = new QPushButton(QStringLiteral("Purge Unused"), left_pane);
    purge_btn_->setToolTip(QStringLiteral("Remove all Blocks not referenced by any Clip on the timeline"));
    pool_btns2->addWidget(purge_btn_);
    left_layout->addLayout(pool_btns2);

    pool_focus_frame_ = new StudioFocusFrame(left_pane);
    pool_list_ = new QListWidget(pool_focus_frame_);
    pool_list_->setContextMenuPolicy(Qt::CustomContextMenu);
    pool_list_->setToolTip(QStringLiteral("Block Pool — right-click or use d / n / Del (Ctrl+6)"));
    pool_list_->viewport()->installEventFilter(this);
    pool_focus_frame_->setChildWidget(pool_list_);
    left_layout->addWidget(pool_focus_frame_, 1);

    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        loadPoolFontSize(settings);
    }
    applyPoolFontSize();

    // =======================================================================
    // Center Pane: Transport Bar (Loop, Transport, Ch, GM) + Editor Tabs
    // =======================================================================
    auto* center_pane = new QWidget(splitter_);
    center_pane->setMinimumWidth(260);
    auto* center_layout = new QVBoxLayout(center_pane);
    center_layout->setContentsMargins(2, 2, 2, 2);
    center_layout->setSpacing(4);

    auto* transport_scroll = new ScrollableToolbar(center_pane);
    transport_bar_widget_ = transport_scroll->contentWidget();
    auto* audition_bar = transport_scroll->contentLayout();
    audition_bar->setSpacing(6);

    loop_check_ = new QCheckBox(QStringLiteral("Loop (l)"), transport_bar_widget_);
    loop_check_->setObjectName(QStringLiteral("blockLoopCheck"));
    loop_check_->setChecked(true);
    loop_check_->setToolTip(QStringLiteral("Toggle Block loop playback (L)"));
    audition_bar->addWidget(loop_check_);

    transport_slot_layout_ = new QHBoxLayout();
    transport_slot_layout_->setContentsMargins(0, 0, 0, 0);
    transport_slot_layout_->setSpacing(2);
    audition_bar->addLayout(transport_slot_layout_);

    auto* ch_label = new QLabel(QStringLiteral("Ch:"), transport_bar_widget_);
    ch_spin_ = new QSpinBox(transport_bar_widget_);
    ch_spin_->setObjectName(QStringLiteral("blockAuditionChannelSpin"));
    ch_spin_->setRange(1, 16);
    ch_spin_->setValue(16);
    ch_spin_->setToolTip(QStringLiteral("Default / Audition MIDI channel (1-16, default 16); Track channel overrides on timeline"));
    gm_program_combo_ = new QComboBox(transport_bar_widget_);
    gm_program_combo_->setObjectName(QStringLiteral("blockAuditionGmProgramCombo"));
    gm_program_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    gm_program_combo_->setMinimumWidth(140);
    gm_program_combo_->setMaximumWidth(210);
    gm_program_combo_->setToolTip(QStringLiteral("Select a General MIDI patch (0-127) to send an immediate Program Change on Ch"));
    gm_program_combo_->addItem(QStringLiteral("GM: --"), -1);
    for (int p = 0; p < 128; ++p) {
        gm_program_combo_->addItem(
            QStringLiteral("%1: %2")
                .arg(p, 3, 10, QLatin1Char('0'))
                .arg(QString::fromLatin1(kGmProgramNames[static_cast<size_t>(p)])),
            p);
    }
    audition_bar->addWidget(ch_label);
    audition_bar->addWidget(ch_spin_);
    audition_bar->addWidget(gm_program_combo_);

    auto* rec_sep = new QFrame(transport_bar_widget_);
    rec_sep->setFrameShape(QFrame::VLine);
    rec_sep->setFrameShadow(QFrame::Sunken);
    audition_bar->addWidget(rec_sep);

    rec_btn_ = new QPushButton(QStringLiteral("Rec (Live) (r)"), transport_bar_widget_);
    rec_btn_->setObjectName(QStringLiteral("blockRecLiveBtn"));
    rec_btn_->setCheckable(true);
    rec_btn_->setToolTip(QStringLiteral("Arm live MIDI recording onto the selected Block (r)"));
    rec_btn_->setStyleSheet(QStringLiteral(
        "QPushButton { font-weight: bold; }"
        "QPushButton:checked { background-color: #c0392b; color: white; }"));
    audition_bar->addWidget(rec_btn_);

    metronome_combo_ = new QComboBox(transport_bar_widget_);
    metronome_combo_->setObjectName(QStringLiteral("blockMetronomeCombo"));
    metronome_combo_->addItem(QStringLiteral("Click: Off"), 0);
    metronome_combo_->addItem(QStringLiteral("Click: Audio"), 1);
    metronome_combo_->addItem(QStringLiteral("Click: Ch10 HH"), 2);
    metronome_combo_->setCurrentIndex(1);  // Default: Audio
    metronome_combo_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    metronome_combo_->setToolTip(QStringLiteral(
        "Metronome mode during Rec (Live): Off, built-in Audio click, or MIDI Ch 10 Closed Hi-Hat (volume in Settings)"));
    connect(metronome_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (metronome_combo_) {
                    emit metronomeModeChanged(metronome_combo_->currentData().toInt());
                }
            });
    audition_bar->addWidget(metronome_combo_);

    rec_mode_combo_ = new QComboBox(transport_bar_widget_);
    rec_mode_combo_->setObjectName(QStringLiteral("blockRecModeCombo"));
    rec_mode_combo_->addItem(QStringLiteral("Overdub"), 0);
    rec_mode_combo_->addItem(QStringLiteral("Replace"), 1);
    rec_mode_combo_->setToolTip(QStringLiteral("Live recording mode: Overdub (merge) or Replace existing notes"));
    audition_bar->addWidget(rec_mode_combo_);

    auto_q_check_ = new QCheckBox(QStringLiteral("Auto-Q"), transport_bar_widget_);
    auto_q_check_->setObjectName(QStringLiteral("blockAutoQCheck"));
    auto_q_check_->setChecked(true);
    auto_q_check_->setToolTip(QStringLiteral("Automatically quantize live-recorded notes to the current Piano Roll grid"));
    audition_bar->addWidget(auto_q_check_);

    step_in_btn_ = new QPushButton(QStringLiteral("Step In"), transport_bar_widget_);
    step_in_btn_->setObjectName(QStringLiteral("blockStepInBtn"));
    step_in_btn_->setCheckable(true);
    step_in_btn_->setToolTip(QStringLiteral("Toggle Step Input mode: play MIDI keyboard to enter notes step-by-step into the selected Block"));
    step_in_btn_->setStyleSheet(QStringLiteral(
        "QPushButton { font-weight: bold; }"
        "QPushButton:checked { background-color: #1e88e5; color: white; }"));
    audition_bar->addWidget(step_in_btn_);

    rest_btn_ = new QPushButton(QStringLiteral("Rest"), transport_bar_widget_);
    rest_btn_->setObjectName(QStringLiteral("blockStepRestBtn"));
    rest_btn_->setMaximumWidth(48);
    rest_btn_->setToolTip(QStringLiteral("Advance Block Step Input cursor forward by one rest step"));
    rew_step_btn_ = new QPushButton(QStringLiteral("|<"), transport_bar_widget_);
    rew_step_btn_->setObjectName(QStringLiteral("blockStepRewindBtn"));
    rew_step_btn_->setMaximumWidth(32);
    rew_step_btn_->setToolTip(QStringLiteral("Reset Block Step Input cursor back to the beginning of the Block"));
    audition_bar->addWidget(rest_btn_);
    audition_bar->addWidget(rew_step_btn_);

    audition_bar->addStretch(1);
    center_layout->addWidget(transport_scroll);

    editor_focus_frame_ = new StudioFocusFrame(center_pane);
    editor_tabs_ = new QTabWidget(editor_focus_frame_);
    editor_tabs_->setTabPosition(QTabWidget::West);
    piano_roll_ = new PianoRollWidget(
        song_, undo_stack_,
        [this](const QString& bid) { notifyBlockMutated(bid); },
        editor_tabs_,
        true);
    tracker_editor_ = new TrackerEditorWidget(
        song_, undo_stack_,
        [this](const QString& bid) { notifyBlockMutated(bid); },
        editor_tabs_);
    event_list_ = new EventListWidget(
        song_, undo_stack_,
        [this](const QString& bid) { notifyBlockMutated(bid); },
        editor_tabs_);
    editor_tabs_->addTab(piano_roll_, QStringLiteral("Piano Roll"));
    editor_tabs_->addTab(tracker_editor_, QStringLiteral("Tracker"));
    editor_tabs_->addTab(event_list_, QStringLiteral("Events"));
    editor_tabs_->setTabToolTip(0, QStringLiteral("Piano Roll editor (Ctrl+3)"));
    editor_tabs_->setTabToolTip(1, QStringLiteral("Tracker editor (Ctrl+4)"));
    editor_tabs_->setTabToolTip(2, QStringLiteral("MIDI Event List editor (Ctrl+5)"));
    piano_roll_->setZoomSettingsKey(QStringLiteral("ui/blocks_piano_roll_zoom_ppt"));
    tracker_editor_->setFontSettingsKey(QStringLiteral("ui/blocks_tracker_font_px"));
    editor_focus_frame_->setChildWidget(editor_tabs_);
    center_layout->addWidget(editor_focus_frame_, 1);

    connect(editor_tabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        if (destroying_ || switching_focus_) return;
        if (idx == 0) {
            active_focus_pane_ = FocusPane::PianoRoll;
            if (piano_roll_) piano_roll_->focusCanvas();
        } else if (idx == 1) {
            active_focus_pane_ = FocusPane::Tracker;
            if (tracker_editor_) tracker_editor_->focusCanvas();
        } else if (idx == 2) {
            active_focus_pane_ = FocusPane::Events;
            if (event_list_) event_list_->focusTable();
        }
        updateFocusVisuals();
    });

    // =======================================================================
    // Right Pane: Block Metadata + Insert FX Rack + Render / Bake
    // =======================================================================
    right_pane_ = new QWidget(splitter_);
    right_pane_->setMinimumWidth(220);
    auto* right_pane = right_pane_;
    auto* right_layout = new QVBoxLayout(right_pane);
    right_layout->setContentsMargins(2, 2, 2, 2);
    right_layout->setSpacing(6);

    auto* meta_group = new QGroupBox(QStringLiteral("Block Metadata"), right_pane);
    auto* meta_form = new QFormLayout(meta_group);
    meta_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    id_label_ = new QLabel(QStringLiteral("-"), meta_group);
    id_label_->setMinimumWidth(0);
    id_label_->setStyleSheet(QStringLiteral("font-weight: bold;"));
    name_edit_ = new QLineEdit(meta_group);
    name_edit_->setMinimumWidth(0);
    name_edit_->setToolTip(QStringLiteral("Edit display name of the selected Block"));
    bars_spin_ = new QSpinBox(meta_group);
    bars_spin_->setRange(1, 64);
    bars_spin_->setToolTip(QStringLiteral("Block length in bars (1-64)"));
    lpb_combo_ = new QComboBox(meta_group);
    lpb_combo_->setToolTip(QStringLiteral("Tracker Lines Per Beat (LPB) resolution for this Block"));
    for (int lpb : {1, 2, 4, 8, 16}) {
        lpb_combo_->addItem(QString::number(lpb), lpb);
    }
    auto* bars_lpb_row = new QHBoxLayout();
    bars_lpb_row->setSpacing(6);
    bars_lpb_row->addWidget(bars_spin_, 1);
    bars_lpb_row->addWidget(new QLabel(QStringLiteral("LPB:"), meta_group));
    bars_lpb_row->addWidget(lpb_combo_, 1);
    tags_edit_ = new QLineEdit(meta_group);
    tags_edit_->setObjectName(QStringLiteral("blockTagsEdit"));
    tags_edit_->setMinimumWidth(0);
    tags_edit_->setPlaceholderText(QStringLiteral("e.g. jazz, comp, rhodes"));
    tags_edit_->setToolTip(QStringLiteral("Comma-separated tags for filtering in Block Pool and Clip Library"));
    desc_edit_ = new QLineEdit(meta_group);
    desc_edit_->setObjectName(QStringLiteral("blockDescriptionEdit"));
    desc_edit_->setMinimumWidth(0);
    desc_edit_->setPlaceholderText(QStringLiteral("Notes, chords, synth patch..."));
    desc_edit_->setToolTip(QStringLiteral("Optional description or notes for this Block"));
    counts_label_ = new QLabel(QStringLiteral("Src: 0 | Rendered: 0 | Used: 0"), meta_group);
    counts_label_->setMinimumWidth(0);
    counts_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    counts_label_->setStyleSheet(QStringLiteral("font-family: monospace; font-size: 11px;"));

    meta_form->addRow(QStringLiteral("ID:"), id_label_);
    meta_form->addRow(QStringLiteral("Name:"), name_edit_);
    meta_form->addRow(QStringLiteral("Bars:"), bars_lpb_row);
    meta_form->addRow(QStringLiteral("Tags:"), tags_edit_);
    meta_form->addRow(QStringLiteral("Desc:"), desc_edit_);
    meta_form->addRow(counts_label_);
    right_layout->addWidget(meta_group);

    // Insert FX Rack
    auto* fx_group = new QGroupBox(QStringLiteral("MIDI Insert FX Rack"), right_pane);
    fx_group_ = fx_group;
    auto* fx_layout = new QVBoxLayout(fx_group);

    auto* fx_top = new QHBoxLayout();
    add_fx_btn_ = new QToolButton(fx_group);
    add_fx_btn_->setText(QStringLiteral("+ Add FX"));
    add_fx_btn_->setPopupMode(QToolButton::InstantPopup);
    add_fx_btn_->setToolTip(QStringLiteral("Add an algorithmic MIDI processor (Progression, Drum, Bassline, Rhythm Comp, Groove, Modulator, Echo, Scale, Chord, Variation, Optimizer, Arp) to this Block"));
    auto* add_menu = new QMenu(add_fx_btn_);
    auto* add_cp = add_menu->addAction(QStringLiteral("Chord Progression"));
    auto* add_dp = add_menu->addAction(QStringLiteral("Drum Pattern"));
    auto* add_bl = add_menu->addAction(QStringLiteral("Bassline Generator"));
    auto* add_rc = add_menu->addAction(QStringLiteral("Rhythm Comp / Gate"));
    auto* add_gh = add_menu->addAction(QStringLiteral("Groove & Humanizer"));
    auto* add_mm = add_menu->addAction(QStringLiteral("MIDI CC Modulator"));
    auto* add_me = add_menu->addAction(QStringLiteral("MIDI Note Echo"));
    auto* add_sq = add_menu->addAction(QStringLiteral("Scale Quantizer"));
    auto* add_cg = add_menu->addAction(QStringLiteral("Chord Generator"));
    auto* add_cv = add_menu->addAction(QStringLiteral("Chord Variation"));
    auto* add_co = add_menu->addAction(QStringLiteral("Chord Optimizer"));
    auto* add_ap = add_menu->addAction(QStringLiteral("Arpeggiator"));
    add_fx_btn_->setMenu(add_menu);
    fx_top->addWidget(add_fx_btn_);

    fx_presets_btn_ = new QToolButton(fx_group);
    fx_presets_btn_->setObjectName(QStringLiteral("fxPresetsBtn"));
    fx_presets_btn_->setText(QStringLiteral("Presets"));
    fx_presets_btn_->setPopupMode(QToolButton::InstantPopup);
    fx_presets_btn_->setToolTip(QStringLiteral("Load (Replace or Append), save, import, export, or install starter FX Chain Presets (.mfx.json)"));
    fx_presets_menu_ = new QMenu(fx_presets_btn_);
    fx_presets_menu_->setObjectName(QStringLiteral("fxPresetsMenu"));
    connect(fx_presets_menu_, &QMenu::aboutToShow, this, &BlockStudioWidget::rebuildFxPresetsMenu);
    fx_presets_btn_->setMenu(fx_presets_menu_);
    fx_top->addWidget(fx_presets_btn_);

    fx_top->addStretch(1);
    fx_cc_matrix_btn_ = new QPushButton(QStringLiteral("CC"), fx_group);
    fx_cc_matrix_btn_->setObjectName(QStringLiteral("fxRackCcMatrixBtn"));
    fx_cc_matrix_btn_->setStyleSheet(QStringLiteral("padding: 2px 8px;"));
    fx_cc_matrix_btn_->setToolTip(QStringLiteral(
        "Open Block Dummy CC Modulation Matrix (inspect & jump to Piano Roll CC50-CC60 lanes)"));
    fx_top->addWidget(fx_cc_matrix_btn_);
    fx_layout->addLayout(fx_top);

    fx_focus_frame_ = new StudioFocusFrame(fx_group);
    fx_list_ = new QListWidget(fx_focus_frame_);
    fx_list_->setToolTip(QStringLiteral("MIDI Insert FX chain for the selected Block (Ctrl+1)"));
    fx_list_->viewport()->installEventFilter(this);
    fx_focus_frame_->setChildWidget(fx_list_);
    fx_layout->addWidget(fx_focus_frame_, 1);

    connect(fx_cc_matrix_btn_, &QPushButton::clicked, this, &BlockStudioWidget::openCcMatrixDialog);
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        loadFxFontSize(settings);
    }
    applyFxFontSize();

    auto* fx_btns = new QHBoxLayout();
    fx_edit_btn_ = new QPushButton(QStringLiteral("Edit"), fx_group);
    fx_edit_btn_->setToolTip(QStringLiteral("Open parameter editor for the selected MIDI processor"));
    fx_up_btn_ = new QPushButton(QStringLiteral("↑"), fx_group);
    fx_up_btn_->setToolTip(QStringLiteral("Move selected MIDI processor earlier in the chain"));
    fx_down_btn_ = new QPushButton(QStringLiteral("↓"), fx_group);
    fx_down_btn_->setToolTip(QStringLiteral("Move selected MIDI processor later in the chain"));
    fx_dup_btn_ = new QPushButton(QStringLiteral("Dup"), fx_group);
    fx_dup_btn_->setToolTip(QStringLiteral("Duplicate selected MIDI processor"));
    fx_rem_btn_ = new QPushButton(QStringLiteral("×"), fx_group);
    fx_rem_btn_->setToolTip(QStringLiteral("Remove selected MIDI processor from the chain"));
    fx_up_btn_->setMaximumWidth(30);
    fx_down_btn_->setMaximumWidth(30);
    fx_rem_btn_->setMaximumWidth(30);
    fx_dup_btn_->setMaximumWidth(40);
    fx_btns->addWidget(fx_edit_btn_);
    fx_btns->addWidget(fx_up_btn_);
    fx_btns->addWidget(fx_down_btn_);
    fx_btns->addWidget(fx_dup_btn_);
    fx_btns->addWidget(fx_rem_btn_);
    fx_layout->addLayout(fx_btns);

    right_layout->addWidget(fx_group, 1);

    // Render / Bake buttons
    auto* render_group = new QGroupBox(QStringLiteral("Render Output"), right_pane);
    auto* render_layout = new QVBoxLayout(render_group);
    render_new_btn_ = new QPushButton(QStringLiteral("Render to New Block"), render_group);
    render_new_btn_->setToolTip(
        QStringLiteral("Create a new static MIDI Block from the rendered FX output while keeping this algorithmic block intact."));
    bake_btn_ = new QPushButton(QStringLiteral("Bake In-Place"), render_group);
    bake_btn_->setToolTip(
        QStringLiteral("Replace this block's notes with the rendered FX output and clear the FX rack."));
    render_layout->addWidget(render_new_btn_);
    render_layout->addWidget(bake_btn_);
    right_layout->addWidget(render_group);

    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setStretchFactor(2, 0);
    splitter_->setSizes({210, 580, 300});

    // Wire preview & maximize signals upward
    connect(piano_roll_, &PianoRollWidget::previewNoteRequested,
            this, &BlockStudioWidget::previewNoteRequested);
    connect(piano_roll_, &PianoRollWidget::maximizeToggled,
            this, [this](bool maximized) {
                if (maximized) {
                    saved_splitter_sizes_ = splitter_->sizes();
                    if (left_pane_) left_pane_->hide();
                    if (right_pane_) right_pane_->hide();
                } else {
                    if (left_pane_) left_pane_->show();
                    if (right_pane_) right_pane_->show();
                    if (saved_splitter_sizes_.size() == 3) {
                        splitter_->setSizes(saved_splitter_sizes_);
                    }
                }
            });
    connect(tracker_editor_, &TrackerEditorWidget::previewNoteRequested,
            this, &BlockStudioWidget::previewNoteRequested);
    connect(event_list_, &EventListWidget::previewNoteRequested,
            this, &BlockStudioWidget::previewNoteRequested);

    // Wire Pool controls
    connect(search_edit_, &QLineEdit::textChanged, this, [this] { populatePoolList(); });
    connect(filter_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { populatePoolList(); });
    connect(tag_filter_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { populatePoolList(); });
    connect(pool_list_, &QListWidget::currentItemChanged,
            this, [this](QListWidgetItem* cur, QListWidgetItem*) {
                if (reloading_ || !cur) return;
                const QString bid = cur->data(Qt::UserRole).toString();
                if (!bid.isEmpty() && bid != selected_block_id_) {
                    selectBlock(bid);
                }
            });
    connect(pool_list_, &QWidget::customContextMenuRequested,
            this, &BlockStudioWidget::showPoolContextMenu);
    connect(new_btn, &QPushButton::clicked, this, [this] { createNewBlockProgrammatic(); });
    connect(pool_up_btn_, &QPushButton::clicked, this, [this] { moveSelectedPoolBlock(-1); });
    connect(pool_down_btn_, &QPushButton::clicked, this, [this] { moveSelectedPoolBlock(1); });
    connect(purge_btn_, &QPushButton::clicked, this, [this] { purgeUnusedBlocks(); });

    // Wire Block Loop toggle & GM Program Change selector
    connect(loop_check_, &QCheckBox::toggled, this, [this](bool checked) {
        if (reloading_) return;
        emit auditionLoopChanged(checked);
    });
    connect(gm_program_combo_, QOverload<int>::of(&QComboBox::activated),
            this, [this](int idx) {
                if (reloading_ || !gm_program_combo_ || idx < 0) return;
                sendAuditionProgramChange(gm_program_combo_->itemData(idx).toInt());
            });
    connect(rec_btn_, &QPushButton::toggled, this, [this](bool armed) {
        if (reloading_) return;
        setLiveRecordArmed(armed);
    });
    connect(step_in_btn_, &QPushButton::toggled, this, [this](bool active) {
        if (reloading_) return;
        setStepInputActive(active);
    });
    connect(rest_btn_, &QPushButton::clicked, this, [this] {
        const Tick step = std::max<Tick>(60, piano_roll_ ? piano_roll_->snapGridTicks() : 240);
        const auto* blk = selected_block_id_.isEmpty() ? nullptr : song_.findBlock(selected_block_id_.toStdString());
        const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
        setStepCursorTick((step_cursor_tick_ + step) % len);
    });
    connect(rew_step_btn_, &QPushButton::clicked, this, [this] {
        setStepCursorTick(0);
    });

    // Wire Metadata
    connect(name_edit_, &QLineEdit::editingFinished, this, [this] { onMetadataEdited(); });
    connect(tags_edit_, &QLineEdit::editingFinished, this, [this] { onMetadataEdited(); });
    connect(desc_edit_, &QLineEdit::editingFinished, this, [this] { onMetadataEdited(); });
    connect(ch_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { onMetadataEdited(); });
    connect(bars_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { onMetadataEdited(); });
    connect(lpb_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { onMetadataEdited(); });

    // Wire Insert FX Rack
    connect(add_cp, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("ChordProgression"));
    });
    connect(add_dp, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("DrumPattern"));
    });
    connect(add_bl, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("BasslineGenerator"));
    });
    connect(add_rc, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("RhythmComp"));
    });
    connect(add_gh, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("GrooveHumanizer"));
    });
    connect(add_mm, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("MidiModulator"));
    });
    connect(add_me, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("MidiNoteEcho"));
    });
    connect(add_sq, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("ScaleQuantizer"));
    });
    connect(add_cg, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("ChordGenerator"));
    });
    connect(add_cv, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("ChordVariation"));
    });
    connect(add_co, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("ChordOptimizer"));
    });
    connect(add_ap, &QAction::triggered, this, [this] {
        addProcessorToSelected(QStringLiteral("Arpeggiator"));
    });
    connect(fx_list_, &QListWidget::itemChanged, this, &BlockStudioWidget::onFxItemChanged);
    connect(fx_list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (reloading_ || !item) return;
        updateFxButtonsState();
        const int row = fx_list_->row(item);
        if (row >= 0) {
            openProcessorEditor(static_cast<size_t>(row));
        }
    });
    connect(fx_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (reloading_ || !item) return;
        const int row = fx_list_->row(item);
        if (row >= 0) {
            openProcessorEditor(static_cast<size_t>(row));
        }
    });
    connect(fx_list_, &QListWidget::currentRowChanged, this, [this](int) {
        updateFxButtonsState();
    });
    connect(fx_edit_btn_, &QPushButton::clicked, this, [this] {
        const int row = currentFxRow();
        if (row >= 0) openProcessorEditor(static_cast<size_t>(row));
    });
    connect(fx_up_btn_, &QPushButton::clicked, this, [this] {
        const int row = currentFxRow();
        if (row > 0) moveProcessorInSelected(static_cast<size_t>(row), static_cast<size_t>(row - 1));
    });
    connect(fx_down_btn_, &QPushButton::clicked, this, [this] {
        const int row = currentFxRow();
        if (row >= 0) moveProcessorInSelected(static_cast<size_t>(row), static_cast<size_t>(row + 1));
    });
    connect(fx_dup_btn_, &QPushButton::clicked, this, [this] {
        const int row = currentFxRow();
        if (row >= 0) duplicateProcessorInSelected(static_cast<size_t>(row));
    });
    connect(fx_rem_btn_, &QPushButton::clicked, this, [this] {
        const int row = currentFxRow();
        if (row >= 0) removeProcessorFromSelected(static_cast<size_t>(row));
    });

    // Wire Render buttons
    connect(render_new_btn_, &QPushButton::clicked, this, [this] { renderSelectedToNewBlock(); });
    connect(bake_btn_, &QPushButton::clicked, this, [this] { bakeSelectedInPlace(); });
}

void BlockStudioWidget::refreshAll() {
    if (!selected_block_id_.isEmpty() && !song_.findBlock(selected_block_id_.toStdString())) {
        selected_block_id_.clear();
    }
    if (selected_block_id_.isEmpty() && !song_.blocks.empty()) {
        std::vector<std::string> ids;
        ids.reserve(song_.blocks.size());
        for (const auto& [id, _] : song_.blocks) {
            ids.push_back(id);
        }
        std::sort(ids.begin(), ids.end());
        selected_block_id_ = QString::fromStdString(ids.front());
    }

    populatePoolList();
    populateMetadataAndFx();

    if (!selected_block_id_.isEmpty()) {
        piano_roll_->setContext(selected_block_id_, -1, -1);
        tracker_editor_->setBlock(selected_block_id_);
        if (event_list_) event_list_->setBlock(selected_block_id_);
    } else {
        piano_roll_->setContext(QString(), -1, -1);
        tracker_editor_->setBlock(QString());
        if (event_list_) event_list_->setBlock(QString());
    }
    if (fx_editor_ && fx_editor_->isVisible()) {
        fx_editor_->refreshFromSong();
    }
}

void BlockStudioWidget::refreshFromBlock(const QString& block_id) {
    populatePoolList();
    if (block_id == selected_block_id_) {
        populateMetadataAndFx();
        piano_roll_->refreshFromBlock();
        tracker_editor_->refreshFromBlock();
        if (event_list_) event_list_->refreshFromBlock();
        if (fx_editor_ && fx_editor_->blockId() == block_id) {
            fx_editor_->refreshFromSong();
        }
    }
}

void BlockStudioWidget::selectBlock(const QString& block_id) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return;
    }
    if (block_id != selected_block_id_) {
        finalizeActiveLiveRecording();
    }
    selected_block_id_ = block_id;

    {
        QSignalBlocker sb(pool_list_);
        for (int i = 0; i < pool_list_->count(); ++i) {
            if (pool_list_->item(i)->data(Qt::UserRole).toString() == block_id) {
                pool_list_->setCurrentRow(i);
                break;
            }
        }
    }

    populateMetadataAndFx();
    piano_roll_->setContext(block_id, -1, -1);
    tracker_editor_->setBlock(block_id);
    if (event_list_) event_list_->setBlock(block_id);
    if (fx_editor_ && fx_editor_->isVisible() && fx_editor_->blockId() != block_id) {
        fx_editor_->hide();
    }
    if (isAuditionActive()) {
        emit auditionBlockRequested(block_id, true);
    }
    emit selectedBlockChanged(block_id);
}

void BlockStudioWidget::setPlayheadTick(Tick block_local_tick) {
    if (piano_roll_) {
        piano_roll_->setPlayheadTick(block_local_tick);
    }
    if (tracker_editor_) {
        tracker_editor_->setPlayheadTick(block_local_tick);
    }
    if (event_list_) {
        event_list_->setPlayheadTick(block_local_tick);
    }
}

void BlockStudioWidget::moveEditorCursorToTick(Tick song_tick) {
    const MidiBlock* blk = song_.findBlock(selected_block_id_.toStdString());
    if (!blk || blk->length_ticks <= 0) {
        return;
    }
    const Tick local = std::max<Tick>(0, song_tick) % blk->length_ticks;
    if (piano_roll_) {
        piano_roll_->setKeyboardCursor(local, piano_roll_->cursorPitch());
    }
    if (tracker_editor_) {
        tracker_editor_->setCursorFromTick(local);
    }
    if (event_list_) {
        event_list_->setCursorFromTick(local);
    }
}

void BlockStudioWidget::setAuditionActive(bool active) {
    audition_active_ = active;
}

bool BlockStudioWidget::isAuditionActive() const noexcept {
    return audition_active_;
}

bool BlockStudioWidget::isAuditionLoopEnabled() const noexcept {
    return loop_check_ && loop_check_->isChecked();
}

void BlockStudioWidget::setAuditionLoopEnabled(bool enabled) {
    if (!loop_check_) return;
    loop_check_->setChecked(enabled);
}

void BlockStudioWidget::setLiveRecordArmed(bool armed) {
    if (!armed) {
        finalizeActiveLiveRecording();
    }
    if (rec_btn_) {
        QSignalBlocker sb(rec_btn_);
        rec_btn_->setChecked(armed);
    }
    if (armed) {
        if (step_in_btn_ && step_in_btn_->isChecked()) {
            QSignalBlocker sb(step_in_btn_);
            step_in_btn_->setChecked(false);
        }
        if (piano_roll_) {
            piano_roll_->setStepCursorTick(-1);
        }
    }
    emit liveRecordArmedChanged(armed);
}

bool BlockStudioWidget::isLiveRecordArmed() const noexcept {
    return rec_btn_ && rec_btn_->isChecked();
}

int BlockStudioWidget::metronomeMode() const noexcept {
    return metronome_combo_ ? metronome_combo_->currentData().toInt() : 1;
}

void BlockStudioWidget::setMetronomeMode(int mode) {
    if (!metronome_combo_) {
        return;
    }
    const int idx = metronome_combo_->findData(mode);
    if (idx < 0) {
        return;
    }
    QSignalBlocker sb(metronome_combo_);
    metronome_combo_->setCurrentIndex(idx);
}

void BlockStudioWidget::setStepInputActive(bool active) {
    if (step_in_btn_) {
        QSignalBlocker sb(step_in_btn_);
        step_in_btn_->setChecked(active);
    }
    if (active) {
        if (rec_btn_ && rec_btn_->isChecked()) {
            finalizeActiveLiveRecording();
            QSignalBlocker sb(rec_btn_);
            rec_btn_->setChecked(false);
            emit liveRecordArmedChanged(false);
        }
        if (piano_roll_) {
            piano_roll_->setStepCursorTick(step_cursor_tick_);
        }
    } else {
        if (piano_roll_) {
            piano_roll_->setStepCursorTick(-1);
        }
    }
}

bool BlockStudioWidget::isStepInputActive() const noexcept {
    return step_in_btn_ && step_in_btn_->isChecked();
}

void BlockStudioWidget::setRecordReplaceMode(bool replace) {
    if (rec_mode_combo_) {
        rec_mode_combo_->setCurrentIndex(replace ? 1 : 0);
    }
}

void BlockStudioWidget::setAutoQuantizeRecorded(bool enabled) {
    if (auto_q_check_) {
        auto_q_check_->setChecked(enabled);
    }
}

void BlockStudioWidget::setStepCursorTick(Tick tick) {
    step_cursor_tick_ = std::max<Tick>(0, tick);
    if (piano_roll_ && isStepInputActive()) {
        piano_roll_->setStepCursorTick(step_cursor_tick_);
    }
}

void BlockStudioWidget::processRecordedMidiIn(const TimedMidiMessage& tm, bool is_playing) {
    if (selected_block_id_.isEmpty()) {
        return;
    }
    MidiBlock* blk = song_.findBlock(selected_block_id_.toStdString());
    if (!blk) {
        return;
    }
    const uint8_t target_ch = static_cast<uint8_t>(blk->default_channel & 0x0F);
    const QString qbid = selected_block_id_;
    const Tick nat = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);

    // 1. Step Input Mode (transport stopped)
    if (isStepInputActive() && !is_playing) {
        if (tm.msg.type == MidiEventType::NoteOn && tm.msg.data2 > 0) {
            const Tick raw_snap = piano_roll_ ? piano_roll_->snapGridTicks() : 240;
            const Tick snap = (raw_snap <= 1) ? kPPQ : std::max<Tick>(60, raw_snap);
            const Tick insert_at = step_cursor_tick_ % nat;
            const Tick dur = std::max<Tick>(60, std::min<Tick>(snap, nat - insert_at));

            MidiBlock before = *blk;
            MidiBlock after = *blk;
            after.addNote(insert_at, dur, tm.msg.data1, tm.msg.data2, 0, target_ch);
            pushBlockEdit(undo_stack_, song_, qbid, std::move(before), after,
                          QStringLiteral("Step Input Note"),
                          [this](const QString& bid) { notifyBlockMutated(bid); });
            step_cursor_tick_ = (insert_at + snap) % nat;
            if (piano_roll_) {
                piano_roll_->setStepCursorTick(step_cursor_tick_);
                piano_roll_->followEnteredNote(insert_at, tm.msg.data1);
            }
        }
        return;
    }

    // 2. Live Record Mode (Block playback active)
    if (!isLiveRecordArmed() || !is_playing) {
        return;
    }

    const Tick local_tick = std::max<Tick>(0, tm.tick) % nat;
    last_rec_local_tick_ = local_tick;

    auto ensureSession = [&] {
        if (!rec_dirty_) {
            rec_dirty_ = true;
            rec_channel_ = target_ch;
            rec_block_id_ = qbid;
            rec_before_block_ = *blk;
            rec_open_notes_.fill({});
            if (rec_mode_combo_ && rec_mode_combo_->currentData().toInt() == 1) {
                blk->clearNotes();
            }
        }
    };

    const bool auto_q = auto_q_check_ && auto_q_check_->isChecked();
    const Tick q_grid = piano_roll_ ? piano_roll_->snapGridTicks() : 240;

    if (tm.msg.type == MidiEventType::NoteOn && tm.msg.data2 > 0) {
        ensureSession();
        Tick st = local_tick;
        if (auto_q && q_grid > 1) {
            st = ((st + q_grid / 2) / q_grid) * q_grid;
            if (st >= nat) st = nat - 1;
        }
        const uint8_t rec_pitch = static_cast<uint8_t>(tm.msg.data1 & 0x7F);
        auto& prev_open = rec_open_notes_[rec_pitch];
        if (prev_open.active) {
            const Tick raw_d = (tm.tick > prev_open.raw_global_tick) ? (tm.tick - prev_open.raw_global_tick) : 120;
            const Tick max_d = std::max<Tick>(1, nat - prev_open.start_local_tick);
            blk->addNote(prev_open.start_local_tick, std::min<Tick>(max_d, std::max<Tick>(30, raw_d)),
                         rec_pitch, prev_open.velocity, 0, rec_channel_);
            prev_open.active = false;
        }
        rec_open_notes_[rec_pitch] = {true, st, tm.tick, tm.msg.data2};
    } else if (tm.msg.type == MidiEventType::NoteOff ||
               (tm.msg.type == MidiEventType::NoteOn && tm.msg.data2 == 0)) {
        auto& open = rec_open_notes_[tm.msg.data1 & 0x7F];
        if (!open.active) return;
        ensureSession();
        open.active = false;
        Tick raw_dur = (tm.tick > open.raw_global_tick) ? (tm.tick - open.raw_global_tick) : 0;
        if (raw_dur == 0 && tm.tick < open.raw_global_tick) {
            raw_dur = (nat - open.start_local_tick) + local_tick;
        }
        if (raw_dur == 0 && local_tick > open.start_local_tick) {
            raw_dur = local_tick - open.start_local_tick;
        }
        if (raw_dur == 0) {
            raw_dur = std::max<Tick>(120, q_grid);
        }
        const Tick max_dur = std::max<Tick>(1, nat - open.start_local_tick);
        const Tick dur = std::min<Tick>(max_dur, std::max<Tick>(30, raw_dur));
        blk->addNote(open.start_local_tick, dur, tm.msg.data1, open.velocity, tm.msg.data2, rec_channel_);
        if (piano_roll_) piano_roll_->refreshFromBlock();
        if (tracker_editor_) tracker_editor_->refreshFromBlock();
        if (event_list_) event_list_->refreshFromBlock();
    } else if (tm.msg.type == MidiEventType::PitchBend) {
        ensureSession();
        blk->setPitchBendEvent(local_tick, tm.msg.pitch_bend, rec_channel_);
        if (piano_roll_) piano_roll_->refreshFromBlock();
        if (event_list_) event_list_->refreshFromBlock();
    } else if (tm.msg.type == MidiEventType::ControlChange) {
        ensureSession();
        blk->setCCEvent(local_tick, tm.msg.data1, tm.msg.data2, rec_channel_);
        if (piano_roll_) piano_roll_->refreshFromBlock();
        if (event_list_) event_list_->refreshFromBlock();
    }
}

void BlockStudioWidget::resetLiveRecordingState() {
    rec_dirty_ = false;
    rec_block_id_.clear();
    rec_before_block_ = MidiBlock{};
    rec_open_notes_.fill({});
    last_rec_local_tick_ = 0;
}

void BlockStudioWidget::finalizeActiveLiveRecording() {
    if (!rec_dirty_) {
        return;
    }
    MidiBlock* blk = song_.findBlock(rec_block_id_.toStdString());
    if (!blk) {
        resetLiveRecordingState();
        return;
    }
    const Tick nat = (blk->length_ticks > 0) ? blk->length_ticks : (4 * kPPQ);
    for (uint8_t p = 0; p < kNumNotes; ++p) {
        auto& open = rec_open_notes_[p];
        if (open.active) {
            open.active = false;
            const Tick end_t = (last_rec_local_tick_ > open.start_local_tick)
                                   ? last_rec_local_tick_
                                   : nat;
            const Tick dur = std::max<Tick>(30, end_t - open.start_local_tick);
            blk->addNote(open.start_local_tick, dur, p, open.velocity, 0, rec_channel_);
        }
    }

    MidiBlock after = *blk;
    MidiBlock before = std::move(rec_before_block_);
    const QString bid = rec_block_id_;
    *blk = before;  // undo stack's redo() applies 'after'

    rec_dirty_ = false;
    rec_block_id_.clear();
    rec_open_notes_.fill({});

    pushBlockEdit(undo_stack_, song_, bid, std::move(before), std::move(after),
                  QStringLiteral("Live Record Block"),
                  [this](const QString& edited_id) { notifyBlockMutated(edited_id); });
}

void BlockStudioWidget::focusPane(FocusPane pane) {
    if (destroying_) {
        return;
    }
    const bool prev_switching = switching_focus_;
    switching_focus_ = true;
    active_focus_pane_ = pane;
    if (pane == FocusPane::PianoRoll || pane == FocusPane::Tracker || pane == FocusPane::Events) {
        last_editor_pane_ = pane;
    }
    switch (pane) {
        case FocusPane::BlockPool:
            if (pool_list_) {
                pool_list_->setFocus(Qt::TabFocusReason);
            }
            break;
        case FocusPane::PianoRoll:
            if (editor_tabs_) {
                editor_tabs_->setCurrentIndex(0);
            }
            if (piano_roll_) {
                piano_roll_->focusCanvas();
            }
            break;
        case FocusPane::Tracker:
            if (editor_tabs_) {
                editor_tabs_->setCurrentIndex(1);
            }
            if (tracker_editor_) {
                tracker_editor_->focusCanvas();
            }
            break;
        case FocusPane::Events:
            if (editor_tabs_) {
                editor_tabs_->setCurrentIndex(2);
            }
            if (event_list_) {
                event_list_->focusTable();
            }
            break;
        case FocusPane::FxRack:
            if (fx_list_) {
                if (fx_list_->count() > 0 && fx_list_->currentRow() < 0) {
                    fx_list_->setCurrentRow(0);
                }
                fx_list_->setFocus(Qt::TabFocusReason);
            }
            break;
    }
    switching_focus_ = prev_switching;
    updateFocusVisuals();
}

bool BlockStudioWidget::navigateFocusSpatial(int dx, int dy) {
    if (destroying_ || (dx == 0 && dy == 0)) {
        return false;
    }
    const FocusPane prev = active_focus_pane_;
    if (dx != 0) {
        std::vector<FocusPane> cols;
        cols.reserve(3);
        if (left_pane_ && left_pane_->isVisible()) {
            cols.push_back(FocusPane::BlockPool);
        }
        cols.push_back(last_editor_pane_);
        if (right_pane_ && right_pane_->isVisible()) {
            cols.push_back(FocusPane::FxRack);
        }
        const bool in_editor = (prev == FocusPane::PianoRoll ||
                                prev == FocusPane::Tracker ||
                                prev == FocusPane::Events);
        int cur_col = 0;
        for (int i = 0; i < static_cast<int>(cols.size()); ++i) {
            const FocusPane c = cols[static_cast<size_t>(i)];
            if (c == prev || (in_editor && c == last_editor_pane_)) {
                cur_col = i;
                break;
            }
        }
        const int next_col = std::clamp(cur_col + (dx > 0 ? 1 : -1),
                                        0,
                                        static_cast<int>(cols.size()) - 1);
        const FocusPane target = cols[static_cast<size_t>(next_col)];
        if (target == prev) {
            return false;
        }
        focusPane(target);
        return true;
    }

    // Vertical movement (dy != 0) cycles editor sub-tabs
    const std::array<FocusPane, 3> editors{
        FocusPane::PianoRoll,
        FocusPane::Tracker,
        FocusPane::Events
    };
    int cur_idx = -1;
    for (int i = 0; i < 3; ++i) {
        if (editors[static_cast<size_t>(i)] == prev) {
            cur_idx = i;
            break;
        }
    }
    if (cur_idx < 0) {
        return false;
    }
    const int next_idx = std::clamp(cur_idx + (dy > 0 ? 1 : -1), 0, 2);
    const FocusPane target = editors[static_cast<size_t>(next_idx)];
    if (target == prev) {
        return false;
    }
    focusPane(target);
    return true;
}

void BlockStudioWidget::focusEditor() {
    if (editor_tabs_ && editor_tabs_->currentIndex() == 1) {
        focusPane(FocusPane::Tracker);
    } else if (editor_tabs_ && editor_tabs_->currentIndex() == 2) {
        focusPane(FocusPane::Events);
    } else {
        focusPane(FocusPane::PianoRoll);
    }
}

void BlockStudioWidget::updateFocusVisuals() {
    if (pool_focus_frame_) {
        pool_focus_frame_->setFocused(active_focus_pane_ == FocusPane::BlockPool);
    }
    if (editor_focus_frame_) {
        const bool ed_focused = (active_focus_pane_ == FocusPane::PianoRoll ||
                                 active_focus_pane_ == FocusPane::Tracker ||
                                 active_focus_pane_ == FocusPane::Events);
        editor_focus_frame_->setFocused(ed_focused);
    }
    if (fx_focus_frame_) {
        fx_focus_frame_->setFocused(active_focus_pane_ == FocusPane::FxRack);
    }
}

QWidget* BlockStudioWidget::activeFocusTargetWidget() const noexcept {
    switch (active_focus_pane_) {
        case FocusPane::BlockPool:
            return pool_focus_frame_;
        case FocusPane::PianoRoll:
        case FocusPane::Tracker:
        case FocusPane::Events:
            return editor_focus_frame_;
        case FocusPane::FxRack:
            return fx_focus_frame_;
    }
    return nullptr;
}

QString BlockStudioWidget::activeFocusPaneLabel() const {
    switch (active_focus_pane_) {
        case FocusPane::BlockPool:
            return QStringLiteral("Blocks — Block Pool (Ctrl+6)");
        case FocusPane::PianoRoll:
            return QStringLiteral("Blocks — Piano Roll (Ctrl+3)");
        case FocusPane::Tracker:
            return QStringLiteral("Blocks — Tracker (Ctrl+4)");
        case FocusPane::Events:
            return QStringLiteral("Blocks — Events (Ctrl+5)");
        case FocusPane::FxRack:
            return QStringLiteral("Blocks — Insert FX Rack (Ctrl+1)");
    }
    return QStringLiteral("Blocks");
}

bool BlockStudioWidget::eventFilter(QObject* obj, QEvent* ev) {
    if (destroying_) {
        return false;
    }
    if (ev->type() == QEvent::FocusIn) {
        if (switching_focus_) {
            return false;
        }
        FocusPane next = active_focus_pane_;
        bool matched = false;
        if (obj == pool_list_) {
            next = FocusPane::BlockPool;
            matched = true;
        } else if (piano_roll_ && obj == piano_roll_->canvasWidget()) {
            next = FocusPane::PianoRoll;
            matched = true;
        } else if (tracker_editor_ && obj == tracker_editor_->canvasWidget()) {
            next = FocusPane::Tracker;
            matched = true;
        } else if (event_list_ && obj == event_list_->tableWidget()) {
            next = FocusPane::Events;
            matched = true;
        } else if (obj == fx_list_) {
            next = FocusPane::FxRack;
            matched = true;
        }
        if (matched && next != active_focus_pane_) {
            active_focus_pane_ = next;
            if (next == FocusPane::PianoRoll || next == FocusPane::Tracker || next == FocusPane::Events) {
                last_editor_pane_ = next;
            }
            updateFocusVisuals();
        }
        return false;
    }

    if (ev->type() == QEvent::Wheel &&
        (obj == pool_list_ || (pool_list_ && obj == pool_list_->viewport()))) {
        auto* we = static_cast<QWheelEvent*>(ev);
        if ((we->modifiers() & Qt::ControlModifier) != 0 && we->angleDelta().y() != 0) {
            setPoolFontSizePx(pool_font_px_ + (we->angleDelta().y() > 0 ? 1 : -1), true);
            we->accept();
            return true;
        }
    }
    if (ev->type() == QEvent::Wheel &&
        (obj == fx_list_ || (fx_list_ && obj == fx_list_->viewport()))) {
        auto* we = static_cast<QWheelEvent*>(ev);
        if ((we->modifiers() & Qt::ControlModifier) != 0 && we->angleDelta().y() != 0) {
            setFxFontSizePx(fx_font_px_ + (we->angleDelta().y() > 0 ? 1 : -1), true);
            we->accept();
            return true;
        }
    }

    if (ev->type() == QEvent::ShortcutOverride || ev->type() == QEvent::KeyPress) {
        if (QApplication::activeModalWidget() != nullptr ||
            QApplication::activePopupWidget() != nullptr) {
            return false;
        }
        auto* obj_widget = qobject_cast<QWidget*>(obj);
        const bool in_studio = isVisible() && obj_widget != nullptr &&
                               (obj_widget == this || isAncestorOf(obj_widget));
        if (!in_studio) {
            return false;
        }

        auto* ke = static_cast<QKeyEvent*>(ev);
        QWidget* fw = QApplication::focusWidget();
        const bool in_text_input = qobject_cast<QLineEdit*>(fw) != nullptr ||
                                   qobject_cast<QAbstractSpinBox*>(fw) != nullptr;
        const bool editing_events =
            event_list_ && event_list_->tableWidget() && fw != nullptr &&
            event_list_->tableWidget()->viewport()->isAncestorOf(fw);
        if (in_text_input || editing_events) {
            return false;
        }

        // Global Blocks Loop toggle (L) — matches Tracks Loop (l) shortcut
        if (!(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) &&
            ke->key() == Qt::Key_L) {
            if (ev->type() == QEvent::ShortcutOverride) {
                ke->accept();
                return true;
            }
            if (loop_check_) {
                loop_check_->toggle();
            }
            ke->accept();
            return true;
        }

        // Global Blocks Rec (Live) toggle (R) — skip inside Tracker so QWERTY note R (F+1) stays intact
        const bool in_tracker =
            tracker_editor_ &&
            (obj == tracker_editor_ || tracker_editor_->isAncestorOf(obj_widget));
        if (!in_tracker && !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) &&
            ke->key() == Qt::Key_R) {
            if (ev->type() == QEvent::ShortcutOverride) {
                ke->accept();
                return true;
            }
            if (rec_btn_) {
                rec_btn_->toggle();
            }
            ke->accept();
            return true;
        }

        // Pressing Enter on Block Pool jumps focus straight into the Piano Roll canvas
        if (obj == pool_list_ &&
            (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)) {
            if (ev->type() == QEvent::ShortcutOverride) {
                ke->accept();
                return true;
            }
            focusPane(FocusPane::PianoRoll);
            ke->accept();
            return true;
        }

        // Block Pool keyboard navigation & actions (d / n / Del / Home / End)
        if (obj == pool_list_ && !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
            const bool keypad = (ke->modifiers() & Qt::KeypadModifier) != 0;
            const bool is_home = (ke->key() == Qt::Key_Home) || (keypad && ke->key() == Qt::Key_7);
            const bool is_end = (ke->key() == Qt::Key_End) || (keypad && ke->key() == Qt::Key_1);
            if (is_home || is_end) {
                if (ev->type() == QEvent::ShortcutOverride) {
                    ke->accept();
                    return true;
                }
                if (pool_list_->count() > 0) {
                    const int target = is_home ? 0 : (pool_list_->count() - 1);
                    pool_list_->setCurrentRow(target);
                    if (auto* it = pool_list_->item(target)) {
                        pool_list_->scrollToItem(it);
                    }
                }
                ke->accept();
                return true;
            }
            if (ke->key() == Qt::Key_D) {
                if (ev->type() == QEvent::ShortcutOverride) {
                    ke->accept();
                    return true;
                }
                duplicateSelectedBlock();
                ke->accept();
                return true;
            }
            if (ke->key() == Qt::Key_N) {
                if (ev->type() == QEvent::ShortcutOverride) {
                    ke->accept();
                    return true;
                }
                renameSelectedBlockInteractive();
                ke->accept();
                return true;
            }
            if (ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace ||
                (keypad && ke->key() == Qt::Key_Period)) {
                if (ev->type() == QEvent::ShortcutOverride) {
                    ke->accept();
                    return true;
                }
                deleteSelectedBlockInteractive();
                ke->accept();
                return true;
            }
        }
    }

    return QWidget::eventFilter(obj, ev);
}

void BlockStudioWidget::applyPoolFontSize() {
    if (pool_list_) {
        pool_list_->setStyleSheet(
            QStringLiteral("font-family: monospace; font-size: %1px; border: none;")
                .arg(pool_font_px_));
    }
}

void BlockStudioWidget::setPoolFontSizePx(int px, bool persist) {
    pool_font_px_ = std::clamp(px, kMinPoolFontPx, kMaxPoolFontPx);
    applyPoolFontSize();
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        savePoolFontSize(settings);
    }
}

void BlockStudioWidget::resetPoolFontSize(bool persist) {
    setPoolFontSizePx(kDefaultPoolFontPx, persist);
}

void BlockStudioWidget::savePoolFontSize(QSettings& settings) const {
    settings.setValue(QStringLiteral("ui/block_pool_font_px"), pool_font_px_);
}

void BlockStudioWidget::loadPoolFontSize(QSettings& settings) {
    const int saved = settings.value(QStringLiteral("ui/block_pool_font_px"), kDefaultPoolFontPx).toInt();
    pool_font_px_ = std::clamp(saved, kMinPoolFontPx, kMaxPoolFontPx);
    applyPoolFontSize();
}

void BlockStudioWidget::applyFxFontSize() {
    if (fx_list_) {
        fx_list_->setStyleSheet(
            QStringLiteral("font-family: monospace; font-size: %1px; border: none;")
                .arg(fx_font_px_));
    }
}

void BlockStudioWidget::setFxFontSizePx(int px, bool persist) {
    fx_font_px_ = std::clamp(px, kMinFxFontPx, kMaxFxFontPx);
    applyFxFontSize();
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveFxFontSize(settings);
    }
}

void BlockStudioWidget::resetFxFontSize(bool persist) {
    setFxFontSizePx(kDefaultFxFontPx, persist);
}

void BlockStudioWidget::saveFxFontSize(QSettings& settings) const {
    settings.setValue(QStringLiteral("ui/fx_rack_font_px"), fx_font_px_);
}

void BlockStudioWidget::loadFxFontSize(QSettings& settings) {
    const int saved = settings.value(QStringLiteral("ui/fx_rack_font_px"), kDefaultFxFontPx).toInt();
    fx_font_px_ = std::clamp(saved, kMinFxFontPx, kMaxFxFontPx);
    applyFxFontSize();
}

void BlockStudioWidget::refreshTagFilterCombo() {
    if (!tag_filter_combo_) return;
    const QString prev_tag = tag_filter_combo_->currentData().toString();
    const QStringList all_tags = collectSongBlockTags(song_);
    QSignalBlocker sb(tag_filter_combo_);
    tag_filter_combo_->clear();
    tag_filter_combo_->addItem(QStringLiteral("Tag: All"), QString());
    int restore_idx = 0;
    for (const QString& t : all_tags) {
        tag_filter_combo_->addItem(QLatin1Char('#') + t, t);
        if (!prev_tag.isEmpty() && t.compare(prev_tag, Qt::CaseInsensitive) == 0) {
            restore_idx = tag_filter_combo_->count() - 1;
        }
    }
    tag_filter_combo_->setCurrentIndex(restore_idx);
}

void BlockStudioWidget::populatePoolList() {
    reloading_ = true;
    refreshTagFilterCombo();
    QSignalBlocker sb(pool_list_);
    const QString query = search_edit_ ? search_edit_->text().trimmed() : QString();
    const int filter = filter_combo_ ? filter_combo_->currentData().toInt() : FilterAll;
    const QString selected_tag = tag_filter_combo_ ? tag_filter_combo_->currentData().toString() : QString();

    song_.ensureBlockOrderConsistent();

    pool_list_->clear();
    int row_to_select = -1;
    for (size_t i = 0; i < song_.block_order.size(); ++i) {
        const std::string& id = song_.block_order[i];
        const MidiBlock* blk = song_.findBlock(id);
        if (!blk) continue;

        const bool is_alg = !blk->processors().empty();
        const bool is_mel = blk->is_melody;
        const size_t usage = song_.countBlockUsage(id);

        if (filter == FilterAlgorithmic && !is_alg) continue;
        if (filter == FilterStatic && is_alg) continue;
        if (filter == FilterUnused && usage > 0) continue;

        const QString qid = QString::fromStdString(id);
        const QString qname = QString::fromStdString(blk->name);
        if (!matchesBlockFilter(*blk, qid, query, selected_tag)) {
            continue;
        }

        const int disp_id = static_cast<int>(i) + 1;
        const int bars = std::max(1, static_cast<int>(blk->length_ticks / (4 * kPPQ)));
        const QString badge = (usage > 0) ? QStringLiteral("×%1").arg(usage) : QStringLiteral("0");
        QString flags;
        if (is_mel) flags += QStringLiteral(" [Mel]");
        if (is_alg) flags += QStringLiteral(" [Alg:%1]").arg(blk->processors().size());
        flags += formatTagsBadge(blk->tags);
        const QString text = QStringLiteral("%1: %2 (%3b, %4n, %5)%6\n  %7")
                                 .arg(disp_id)
                                 .arg(qid)
                                 .arg(bars)
                                 .arg(blk->notes().size())
                                 .arg(badge)
                                 .arg(flags)
                                 .arg(qname);
        auto* item = new QListWidgetItem(text, pool_list_);
        item->setData(Qt::UserRole, qid);
        item->setToolTip(buildBlockItemTooltip(
            disp_id, qid, *blk,
            QStringLiteral("Right-click or use d / n / Del to manage.")));
        if (qid == selected_block_id_) {
            row_to_select = pool_list_->count() - 1;
        }
    }

    if (row_to_select >= 0) {
        pool_list_->setCurrentRow(row_to_select);
    }

    const bool has_sel = !selected_block_id_.isEmpty() && song_.findBlock(selected_block_id_.toStdString()) != nullptr;
    const bool can_reorder = has_sel && song_.block_order.size() > 1;
    if (pool_up_btn_) pool_up_btn_->setEnabled(can_reorder);
    if (pool_down_btn_) pool_down_btn_->setEnabled(can_reorder);
    purge_btn_->setEnabled(!song_.unusedBlockIds().empty());
    reloading_ = false;
}

bool BlockStudioWidget::moveSelectedPoolBlock(int delta) {
    QString bid = selected_block_id_;
    if (bid.isEmpty() && pool_list_) {
        if (auto* cur = pool_list_->currentItem()) {
            bid = cur->data(Qt::UserRole).toString();
        }
    }
    if (bid.isEmpty() || delta == 0) {
        return false;
    }
    const auto before_order = song_.block_order;
    song_.ensureBlockOrderConsistent();
    if (!song_.moveBlockOrder(bid.toStdString(), delta)) {
        song_.block_order = before_order;
        return false;
    }
    const auto after_order = song_.block_order;
    song_.block_order = before_order;
    pushBlockOrderEdit(undo_stack_, song_, before_order, after_order,
                       QStringLiteral("Reorder Block Pool"),
                       [this] {
                           populatePoolList();
                           if (piano_roll_) piano_roll_->refreshFromBlock();
                           if (tracker_editor_) tracker_editor_->refreshFromBlock();
                           if (event_list_) event_list_->refreshFromBlock();
                           emit blockPoolChanged();
                       });
    return true;
}

void BlockStudioWidget::renameSelectedBlockInteractive() {
    if (selected_block_id_.isEmpty()) return;
    bool ok = false;
    const QString new_id = QInputDialog::getText(
        this, QStringLiteral("Rename Block ID"),
        QStringLiteral("New ID for %1:").arg(selected_block_id_),
        QLineEdit::Normal, selected_block_id_, &ok).trimmed();
    if (ok && !new_id.isEmpty() && new_id != selected_block_id_) {
        if (!renameSelectedBlockProgrammatic(new_id)) {
            QMessageBox::warning(this, QStringLiteral("Rename Failed"),
                                 QStringLiteral("Block ID '%1' already exists or is invalid.").arg(new_id));
        }
    }
}

void BlockStudioWidget::deleteSelectedBlockInteractive() {
    if (selected_block_id_.isEmpty()) return;
    const size_t used = song_.countBlockUsage(selected_block_id_.toStdString());
    if (used > 0) {
        const auto btn = QMessageBox::question(
            this, QStringLiteral("Delete Referenced Block"),
            QStringLiteral("Block '%1' is used %2 time(s). Deleting it will clear those placements. Continue?")
                .arg(selected_block_id_)
                .arg(used));
        if (btn != QMessageBox::Yes) return;
    }
    deleteSelectedBlockProgrammatic();
}

QMenu* BlockStudioWidget::createPoolContextMenu(QWidget* parent) {
    auto* menu = new QMenu(parent);
    menu->setObjectName(QStringLiteral("blockPoolContextMenu"));
    QAction* dup_act = menu->addAction(QStringLiteral("Duplicate Block (d)"));
    QAction* ren_act = menu->addAction(QStringLiteral("Rename Block (n)"));
    menu->addSeparator();
    QAction* del_act = menu->addAction(QStringLiteral("Delete Block (Del)"));

    connect(dup_act, &QAction::triggered, this, [this] { duplicateSelectedBlock(); });
    connect(ren_act, &QAction::triggered, this, [this] { renameSelectedBlockInteractive(); });
    connect(del_act, &QAction::triggered, this, [this] { deleteSelectedBlockInteractive(); });
    return menu;
}

void BlockStudioWidget::showPoolContextMenu(const QPoint& pos) {
    if (!pool_list_) return;
    QListWidgetItem* item = pool_list_->itemAt(pos);
    if (!item) return;
    pool_list_->setCurrentItem(item);
    const QString bid = item->data(Qt::UserRole).toString();
    if (!bid.isEmpty() && bid != selected_block_id_) {
        selectBlock(bid);
    }
    QPointer<QMenu> menu(createPoolContextMenu(this));
    menu->exec(pool_list_->viewport()->mapToGlobal(pos));
    if (menu) {
        delete menu;
    }
}

void BlockStudioWidget::populateMetadataAndFx() {
    reloading_ = true;
    const int prev_fx_row = fx_list_->currentRow();

    const MidiBlock* blk = selected_block_id_.isEmpty()
                               ? nullptr
                               : song_.findBlock(selected_block_id_.toStdString());
    const bool valid = (blk != nullptr);
    name_edit_->setEnabled(valid);
    if (tags_edit_) tags_edit_->setEnabled(valid);
    if (desc_edit_) desc_edit_->setEnabled(valid);
    ch_spin_->setEnabled(valid);
    if (gm_program_combo_) gm_program_combo_->setEnabled(valid);
    bars_spin_->setEnabled(valid);
    lpb_combo_->setEnabled(valid);
    add_fx_btn_->setEnabled(valid);
    if (fx_presets_btn_) fx_presets_btn_->setEnabled(valid);
    if (loop_check_) loop_check_->setEnabled(valid);
    if (rec_btn_) rec_btn_->setEnabled(valid);
    if (rec_mode_combo_) rec_mode_combo_->setEnabled(valid);
    if (auto_q_check_) auto_q_check_->setEnabled(valid);
    if (step_in_btn_) step_in_btn_->setEnabled(valid);
    if (rest_btn_) rest_btn_->setEnabled(valid);
    if (rew_step_btn_) rew_step_btn_->setEnabled(valid);

    if (!valid) {
        id_label_->setText(QStringLiteral("-"));
        name_edit_->clear();
        if (tags_edit_) {
            QSignalBlocker sb(tags_edit_);
            tags_edit_->clear();
        }
        if (desc_edit_) {
            QSignalBlocker sb(desc_edit_);
            desc_edit_->clear();
        }
        if (gm_program_combo_) {
            QSignalBlocker sb(gm_program_combo_);
            gm_program_combo_->setCurrentIndex(0);
        }
        counts_label_->setText(QStringLiteral("Src: 0 | Rendered: 0 | Used: 0"));
        fx_list_->clear();
        render_new_btn_->setEnabled(false);
        bake_btn_->setEnabled(false);
        updateFxButtonsState();
        reloading_ = false;
        return;
    }

    const int bars = std::clamp(static_cast<int>(blk->length_ticks / (4 * kPPQ)), 1, 64);
    id_label_->setText(selected_block_id_);
    name_edit_->setText(QString::fromStdString(blk->name));
    if (tags_edit_) {
        QSignalBlocker sb(tags_edit_);
        tags_edit_->setText(formatTagsString(blk->tags));
    }
    if (desc_edit_) {
        QSignalBlocker sb(desc_edit_);
        desc_edit_->setText(QString::fromStdString(blk->description));
    }
    ch_spin_->setValue(static_cast<int>(blk->default_channel) + 1);
    if (gm_program_combo_) {
        const int prog = last_audition_gm_program_[static_cast<size_t>(blk->default_channel & 0x0F)];
        QSignalBlocker sb(gm_program_combo_);
        gm_program_combo_->setCurrentIndex((prog >= 0 && prog <= 127) ? (prog + 1) : 0);
    }
    bars_spin_->setValue(bars);
    lpb_combo_->setCurrentIndex(findComboData(lpb_combo_, blk->lpb(), 2));

    const ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
    const auto rendered = blk->renderEffectiveNotes(ctx);
    const size_t usage = song_.countBlockUsage(blk->id);
    counts_label_->setText(QStringLiteral("Src: %1 | Rend: %2 | Used: ×%3")
                               .arg(blk->notes().size())
                               .arg(rendered.size())
                               .arg(usage));

    fx_list_->clear();
    const auto& chain = blk->processors();
    for (size_t i = 0; i < chain.size(); ++i) {
        const IMidiProcessor* proc = chain.stage(i);
        if (!proc) continue;
        const QString label = QStringLiteral("%1. %2 — %3")
                                  .arg(i + 1)
                                  .arg(QString::fromStdString(proc->name()))
                                  .arg(QString::fromStdString(summarizeProcessor(*proc)));
        auto* item = new QListWidgetItem(label, fx_list_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsSelectable | Qt::ItemIsEnabled);
        item->setCheckState(proc->isEnabled() ? Qt::Checked : Qt::Unchecked);
        item->setData(Qt::UserRole, static_cast<qulonglong>(i));
    }
    if (prev_fx_row >= 0 && prev_fx_row < fx_list_->count()) {
        fx_list_->setCurrentRow(prev_fx_row);
    } else if (fx_list_->count() > 0) {
        fx_list_->setCurrentRow(0);
    }

    render_new_btn_->setEnabled(true);
    bake_btn_->setEnabled(!chain.empty());
    updateFxButtonsState();
    updateFxCcButtonBadge();
    if (cc_matrix_dialog_) {
        cc_matrix_dialog_->setBlockId(selected_block_id_);
    }
    reloading_ = false;
}

void BlockStudioWidget::updateFxCcButtonBadge() {
    if (!fx_cc_matrix_btn_) {
        return;
    }
    const MidiBlock* blk = selected_block_id_.isEmpty()
                               ? nullptr
                               : song_.findBlock(selected_block_id_.toStdString());
    const size_t n = blk ? blk->processors().totalCcBindingCount(false) : 0;
    if (n == 0) {
        fx_cc_matrix_btn_->setText(QStringLiteral("CC"));
        fx_cc_matrix_btn_->setStyleSheet(QStringLiteral("padding: 2px 8px;"));
    } else {
        fx_cc_matrix_btn_->setText(QStringLiteral("CC (%1)").arg(n));
        fx_cc_matrix_btn_->setStyleSheet(QStringLiteral(
            "QPushButton { padding: 2px 8px; font-weight: bold; color: #01579b; "
            "background-color: #e1f5fe; border: 1px solid #29b6f6; border-radius: 3px; }"
            "QPushButton:hover { background-color: #b3e5fc; }"));
    }
}

void BlockStudioWidget::openCcMatrixDialog() {
    if (!cc_matrix_dialog_) {
        return;
    }
    cc_matrix_dialog_->setBlockId(selected_block_id_);
    cc_matrix_dialog_->show();
    cc_matrix_dialog_->raise();
    cc_matrix_dialog_->activateWindow();
}

void BlockStudioWidget::updateFxButtonsState() {
    const int row = fx_list_->currentRow();
    const int count = fx_list_->count();
    const bool has_sel = (row >= 0 && row < count);
    fx_edit_btn_->setEnabled(has_sel);
    fx_up_btn_->setEnabled(has_sel && row > 0);
    fx_down_btn_->setEnabled(has_sel && row + 1 < count);
    fx_dup_btn_->setEnabled(has_sel);
    fx_rem_btn_->setEnabled(has_sel);
}

int BlockStudioWidget::currentFxRow() const noexcept {
    return fx_list_ ? fx_list_->currentRow() : -1;
}

void BlockStudioWidget::notifyBlockMutated(const QString& block_id) {
    if (on_block_edited_) {
        on_block_edited_(block_id);
    } else {
        refreshFromBlock(block_id);
    }
}

void BlockStudioWidget::onMetadataEdited() {
    if (reloading_ || selected_block_id_.isEmpty()) return;
    MidiBlock* blk = song_.findBlock(selected_block_id_.toStdString());
    if (!blk) return;

    const Tick new_len = static_cast<Tick>(bars_spin_->value()) * 4 * kPPQ;
    if (new_len < blk->length_ticks) {
        for (const auto& n : blk->notes()) {
            const Tick note_end = n.start_tick + std::max<Tick>(1, n.duration_tick);
            if (n.start_tick >= new_len || note_end > new_len) {
                QSignalBlocker sb(bars_spin_);
                bars_spin_->setValue(std::clamp(static_cast<int>(blk->length_ticks / (4 * kPPQ)), 1, 64));
                emit statusMessageRequested(
                    QStringLiteral("Cannot shrink %1: bar contains notes (clear first)").arg(selected_block_id_),
                    3500);
                return;
            }
        }
    }

    const std::string new_name = name_edit_->text().toStdString();
    const std::string new_desc = desc_edit_ ? desc_edit_->text().trimmed().toStdString() : blk->description;
    const std::vector<std::string> new_tags =
        tags_edit_ ? parseTagsString(tags_edit_->text()) : blk->tags;
    const uint8_t new_ch = static_cast<uint8_t>(std::clamp(ch_spin_->value() - 1, 0, 15));
    const int new_lpb = lpb_combo_->currentData().toInt();

    if (gm_program_combo_) {
        const int prog = last_audition_gm_program_[static_cast<size_t>(new_ch)];
        QSignalBlocker sb(gm_program_combo_);
        gm_program_combo_->setCurrentIndex((prog >= 0 && prog <= 127) ? (prog + 1) : 0);
    }

    if (new_name == blk->name && new_desc == blk->description && new_tags == blk->tags &&
        new_ch == blk->default_channel && new_len == blk->length_ticks && new_lpb == blk->lpb()) {
        if (tags_edit_) {
            QSignalBlocker sb(tags_edit_);
            tags_edit_->setText(formatTagsString(blk->tags));
        }
        return;
    }

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.name = new_name;
    after.description = new_desc;
    after.tags = new_tags;
    after.default_channel = new_ch;
    after.length_ticks = new_len;
    after.setLpb(new_lpb);
    if (tags_edit_) {
        QSignalBlocker sb(tags_edit_);
        tags_edit_->setText(formatTagsString(after.tags));
    }

    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  QStringLiteral("Edit Block Metadata"),
                  [this](const QString& bid) { notifyBlockMutated(bid); });
}

bool BlockStudioWidget::sendAuditionProgramChange(int program) {
    if (!ch_spin_ || !gm_program_combo_) {
        return false;
    }
    const int ch = std::clamp(ch_spin_->value() - 1, 0, kNumChannels - 1);
    const bool valid_prog = (program >= 0 && program <= 127);
    const int clamped = valid_prog ? program : -1;
    last_audition_gm_program_[static_cast<size_t>(ch)] = clamped;
    {
        QSignalBlocker sb(gm_program_combo_);
        gm_program_combo_->setCurrentIndex(valid_prog ? (clamped + 1) : 0);
    }
    if (!valid_prog) {
        return false;
    }
    emit programChangeRequested(static_cast<uint8_t>(ch), static_cast<uint8_t>(clamped));
    emit statusMessageRequested(
        QStringLiteral("Sent GM PC %1 (%2) on Ch %3")
            .arg(clamped)
            .arg(QString::fromLatin1(kGmProgramNames[static_cast<size_t>(clamped)]))
            .arg(ch + 1),
        3000);
    return true;
}

void BlockStudioWidget::onFxItemChanged(QListWidgetItem* item) {
    if (reloading_ || !item) return;
    const int row = fx_list_->row(item);
    if (row < 0) return;
    setProcessorEnabledInSelected(static_cast<size_t>(row), item->checkState() == Qt::Checked);
}

QString BlockStudioWidget::createNewBlockProgrammatic(const QString& prefix) {
    const std::string id = song_.generateUniqueBlockId(prefix.toStdString());
    auto& blk = song_.createBlock(id, "Block " + id, 15, 4 * kPPQ, 4);  // Default MIDI Ch 16
    blk.addNote(0, 4 * kPPQ - 40, 60, 96);
    const QString qid = QString::fromStdString(id);
    selected_block_id_ = qid;
    refreshAll();
    emit blockPoolChanged();
    return qid;
}

QString BlockStudioWidget::duplicateSelectedBlock() {
    if (selected_block_id_.isEmpty()) return {};
    const std::string src_id = selected_block_id_.toStdString();
    const std::string new_id = song_.generateUniqueBlockId(src_id + "_");
    MidiBlock* dup = song_.cloneBlockUnique(src_id, new_id);
    if (!dup) return {};
    dup->name = dup->name + " (Copy)";
    const QString qid = QString::fromStdString(new_id);
    selected_block_id_ = qid;
    refreshAll();
    emit blockPoolChanged();
    return qid;
}

bool BlockStudioWidget::renameSelectedBlockProgrammatic(const QString& new_id) {
    const QString clean = new_id.trimmed();
    if (selected_block_id_.isEmpty() || clean.isEmpty()) return false;
    finalizeActiveLiveRecording();
    const QString old_id = selected_block_id_;
    if (!song_.renameBlock(old_id.toStdString(), clean.toStdString())) {
        return false;
    }
    selected_block_id_ = clean;
    if (fx_editor_ && fx_editor_->blockId() == old_id && fx_editor_->isVisible()) {
        fx_editor_->openForProcessor(clean, fx_editor_->stageIndex());
    }
    refreshAll();
    emit blockRenamed(old_id, clean);
    emit blockPoolChanged();
    return true;
}

bool BlockStudioWidget::deleteSelectedBlockProgrammatic() {
    if (selected_block_id_.isEmpty()) return false;
    finalizeActiveLiveRecording();
    const QString deleted_id = selected_block_id_;
    if (!song_.deleteBlock(deleted_id.toStdString())) {
        return false;
    }
    if (fx_editor_ && fx_editor_->blockId() == deleted_id) {
        fx_editor_->hide();
    }
    selected_block_id_.clear();
    refreshAll();
    emit blockDeleted(deleted_id);
    emit blockPoolChanged();
    return true;
}

int BlockStudioWidget::purgeUnusedBlocks() {
    const auto unused = song_.unusedBlockIds();
    int removed = 0;
    for (const auto& id : unused) {
        if (song_.deleteBlock(id)) {
            ++removed;
            const QString qid = QString::fromStdString(id);
            if (selected_block_id_ == qid) {
                selected_block_id_.clear();
            }
            if (fx_editor_ && fx_editor_->blockId() == qid) {
                fx_editor_->hide();
            }
            emit blockDeleted(qid);
        }
    }
    if (removed > 0) {
        refreshAll();
        emit blockPoolChanged();
    }
    return removed;
}

bool BlockStudioWidget::addProcessorToSelected(const QString& type_name) {
    MidiBlock* blk = selected_block_id_.isEmpty()
                         ? nullptr
                         : song_.findBlock(selected_block_id_.toStdString());
    if (!blk) return false;
    auto proc = createProcessorByType(type_name, song_);
    if (!proc) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    const size_t new_idx = after.processors().size();
    after.processors().add(std::move(proc));
    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  QStringLiteral("Add %1 FX").arg(type_name),
                  [this](const QString& bid) { notifyBlockMutated(bid); });
    if (fx_list_->count() > static_cast<int>(new_idx)) {
        fx_list_->setCurrentRow(static_cast<int>(new_idx));
    }
    return true;
}

bool BlockStudioWidget::removeProcessorFromSelected(size_t index) {
    MidiBlock* blk = selected_block_id_.isEmpty()
                         ? nullptr
                         : song_.findBlock(selected_block_id_.toStdString());
    if (!blk || index >= blk->processors().size()) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.processors().remove(index);
    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  QStringLiteral("Remove FX Slot"),
                  [this](const QString& bid) { notifyBlockMutated(bid); });
    return true;
}

bool BlockStudioWidget::moveProcessorInSelected(size_t from_index, size_t to_index) {
    MidiBlock* blk = selected_block_id_.isEmpty()
                         ? nullptr
                         : song_.findBlock(selected_block_id_.toStdString());
    if (!blk || from_index >= blk->processors().size() || to_index >= blk->processors().size()) {
        return false;
    }

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.processors().move(from_index, to_index);
    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  QStringLiteral("Reorder FX Slot"),
                  [this](const QString& bid) { notifyBlockMutated(bid); });
    if (fx_list_->count() > static_cast<int>(to_index)) {
        fx_list_->setCurrentRow(static_cast<int>(to_index));
    }
    return true;
}

bool BlockStudioWidget::duplicateProcessorInSelected(size_t index) {
    MidiBlock* blk = selected_block_id_.isEmpty()
                         ? nullptr
                         : song_.findBlock(selected_block_id_.toStdString());
    if (!blk || index >= blk->processors().size()) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    after.processors().duplicate(index);
    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  QStringLiteral("Duplicate FX Slot"),
                  [this](const QString& bid) { notifyBlockMutated(bid); });
    if (fx_list_->count() > static_cast<int>(index + 1)) {
        fx_list_->setCurrentRow(static_cast<int>(index + 1));
    }
    return true;
}

bool BlockStudioWidget::setProcessorEnabledInSelected(size_t index, bool enabled) {
    MidiBlock* blk = selected_block_id_.isEmpty()
                         ? nullptr
                         : song_.findBlock(selected_block_id_.toStdString());
    IMidiProcessor* proc = blk ? blk->processors().stage(index) : nullptr;
    if (!blk || !proc || proc->isEnabled() == enabled) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (auto* target = after.processors().stage(index)) {
        target->setEnabled(enabled);
    }
    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  QStringLiteral("Toggle FX Bypass"),
                  [this](const QString& bid) { notifyBlockMutated(bid); });
    return true;
}

void BlockStudioWidget::openProcessorEditor(size_t index) {
    if (!fx_editor_ || selected_block_id_.isEmpty()) return;
    const MidiBlock* blk = song_.findBlock(selected_block_id_.toStdString());
    if (!blk || index >= blk->processors().size()) return;
    fx_editor_->openForProcessor(selected_block_id_, index);
}

QString BlockStudioWidget::renderSelectedToNewBlock() {
    if (selected_block_id_.isEmpty()) return {};
    const std::string src_id = selected_block_id_.toStdString();
    const std::string new_id = song_.generateUniqueBlockId(src_id + "_R");
    if (!song_.renderBlockToNew(src_id, new_id)) {
        return {};
    }
    const QString qid = QString::fromStdString(new_id);
    selected_block_id_ = qid;
    refreshAll();
    emit blockPoolChanged();
    return qid;
}

bool BlockStudioWidget::bakeSelectedInPlace() {
    MidiBlock* blk = selected_block_id_.isEmpty()
                         ? nullptr
                         : song_.findBlock(selected_block_id_.toStdString());
    if (!blk || blk->processors().empty()) return false;

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    const ProcessorContext ctx{song_.bpm, 0, song_.root_key, song_.scale};
    after.bakeProcessorsInPlace(ctx);
    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  QStringLiteral("Bake Block FX"),
                  [this](const QString& bid) { notifyBlockMutated(bid); });
    return true;
}

QString BlockStudioWidget::defaultFxPresetDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
           QStringLiteral("/midiseq/fx_presets");
}

QString BlockStudioWidget::fxPresetDirectory() {
    if (const auto& ov = fxPresetDirOverride(); ov.has_value() && !ov->trimmed().isEmpty()) {
        return ov->trimmed();
    }
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    const QString saved = settings.value(QStringLiteral("paths/fx_preset_dir")).toString().trimmed();
    return saved.isEmpty() ? defaultFxPresetDirectory() : saved;
}

void BlockStudioWidget::setFxPresetDirectory(const QString& dir, bool persist) {
    const QString clean = dir.trimmed();
    if (!persist) {
        if (clean.isEmpty()) {
            fxPresetDirOverride().reset();
        } else {
            fxPresetDirOverride() = clean;
        }
        return;
    }
    fxPresetDirOverride().reset();
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    if (clean.isEmpty()) {
        settings.remove(QStringLiteral("paths/fx_preset_dir"));
    } else {
        settings.setValue(QStringLiteral("paths/fx_preset_dir"), clean);
    }
}

bool BlockStudioWidget::saveFxPresetToFile(const QString& path,
                                           const QString& name,
                                           const QString& category,
                                           const QString& description,
                                           const QStringList& tags) const {
    const MidiBlock* blk = selected_block_id_.isEmpty()
                               ? nullptr
                               : song_.findBlock(selected_block_id_.toStdString());
    if (!blk || path.trimmed().isEmpty()) {
        return false;
    }

    const QFileInfo fi(path);
    QDir parent = fi.dir();
    if (!parent.exists() && !parent.mkpath(QStringLiteral("."))) {
        return false;
    }

    FxPresetData preset;
    QString base_name = name.trimmed();
    if (base_name.isEmpty()) {
        base_name = fi.fileName();
        if (base_name.endsWith(QStringLiteral(".mfx.json"), Qt::CaseInsensitive)) {
            base_name.chop(9);
        } else {
            base_name = fi.completeBaseName();
        }
    }
    preset.name = base_name.toStdString();
    preset.category = category.trimmed().isEmpty() ? "User" : category.trimmed().toStdString();
    preset.description = description.trimmed().toStdString();
    for (const QString& t : tags) {
        const QString trimmed = t.trimmed();
        if (!trimmed.isEmpty()) {
            preset.tags.push_back(trimmed.toStdString());
        }
    }
    preset.recommended_bars = std::max(1, static_cast<int>(blk->length_ticks / (4 * kPPQ)));
    preset.recommended_lpb = blk->lpb();
    preset.recommended_channel = static_cast<int>(blk->default_channel) + 1;
    preset.processors = blk->processors().clone();

    std::string err;
    const bool ok = ProjectSerializer::saveFxPresetToFile(path.toStdString(), preset, &err);
    return ok;
}

bool BlockStudioWidget::loadFxPresetFromFile(const QString& path,
                                             bool append,
                                             QStringList* skipped_types) {
    MidiBlock* blk = selected_block_id_.isEmpty()
                         ? nullptr
                         : song_.findBlock(selected_block_id_.toStdString());
    if (!blk || path.trimmed().isEmpty()) {
        return false;
    }

    FxPresetData preset;
    std::string err;
    std::vector<std::string> skipped;
    if (!ProjectSerializer::loadFxPresetFromFile(path.toStdString(), preset, &err, &skipped)) {
        emit statusMessageRequested(
            QStringLiteral("Failed to load FX preset: %1").arg(QString::fromStdString(err)), 4000);
        return false;
    }

    if (skipped_types) {
        skipped_types->clear();
        for (const auto& s : skipped) {
            skipped_types->push_back(QString::fromStdString(s));
        }
    }

    MidiBlock before = *blk;
    MidiBlock after = *blk;
    if (!append) {
        after.processors().clear();
    }
    for (size_t i = 0; i < preset.processors.size(); ++i) {
        if (const IMidiProcessor* proc = preset.processors.stage(i)) {
            after.processors().add(proc->clone());
        }
    }

    const QString preset_label = preset.name.empty()
                                     ? QFileInfo(path).completeBaseName()
                                     : QString::fromStdString(preset.name);
    const QString undo_desc = append
                                  ? QStringLiteral("Append FX Preset: %1").arg(preset_label)
                                  : QStringLiteral("Load FX Preset: %1").arg(preset_label);
    pushBlockEdit(undo_stack_, song_, selected_block_id_, std::move(before), after,
                  undo_desc,
                  [this](const QString& bid) { notifyBlockMutated(bid); });

    if (!skipped.empty()) {
        QStringList names;
        for (const auto& s : skipped) {
            names.push_back(QString::fromStdString(s));
        }
        emit statusMessageRequested(
            QStringLiteral("Loaded '%1' (skipped unknown FX: %2)")
                .arg(preset_label, names.join(QStringLiteral(", "))),
            4500);
    } else {
        emit statusMessageRequested(
            QStringLiteral("%1 preset '%2' (%3 FX)")
                .arg(append ? QStringLiteral("Appended") : QStringLiteral("Loaded"),
                     preset_label)
                .arg(preset.processors.size()),
            3000);
    }
    return true;
}

int BlockStudioWidget::installStarterFxPresets(const QString& target_dir) {
    const QString root_dir = target_dir.trimmed().isEmpty() ? fxPresetDirectory() : target_dir.trimmed();
    QDir root(root_dir);
    if (!root.exists() && !root.mkpath(QStringLiteral("."))) {
        return 0;
    }

    const auto starters = ProjectSerializer::buildStarterFxPresets();
    int written = 0;
    for (const auto& preset : starters) {
        const QString cat = preset.category.empty()
                                ? QStringLiteral("General")
                                : sanitizePresetFileStem(QString::fromStdString(preset.category));
        const QString stem = sanitizePresetFileStem(QString::fromStdString(preset.name));
        QDir cat_dir(root.filePath(cat));
        if (!cat_dir.exists() && !cat_dir.mkpath(QStringLiteral("."))) {
            continue;
        }
        const QString full_path = cat_dir.filePath(stem + QStringLiteral(".mfx.json"));
        if (QFileInfo::exists(full_path)) {
            continue;
        }
        std::string err;
        if (ProjectSerializer::saveFxPresetToFile(full_path.toStdString(), preset, &err)) {
            ++written;
        }
    }
    return written;
}

void BlockStudioWidget::rebuildFxPresetsMenu() {
    if (!fx_presets_menu_) {
        return;
    }
    fx_presets_menu_->clear();

    std::map<QString, std::vector<FxPresetFileEntry>> grouped;
    scanFxPresetFolder(QDir(fxPresetDirectory()), QString(), 0, grouped);

    // Top level: Replace FX chain directly (Option 1)
    populatePresetMenuHierarchy(fx_presets_menu_, grouped, [this](const QString& path) {
        loadFxPresetFromFile(path, false);
    });

    // Submenu: Append preset to existing FX chain
    fx_presets_menu_->addSeparator();
    QMenu* append_menu = fx_presets_menu_->addMenu(QStringLiteral("Append Preset"));
    append_menu->setToolTip(QStringLiteral("Append a preset's processors to the end of the current FX rack"));
    populatePresetMenuHierarchy(append_menu, grouped, [this](const QString& path) {
        loadFxPresetFromFile(path, true);
    });

    fx_presets_menu_->addSeparator();
    QAction* save_act = fx_presets_menu_->addAction(QStringLiteral("Save Preset..."));
    save_act->setToolTip(QStringLiteral("Save the current FX chain as a .mfx.json preset in your FX Presets Folder"));
    connect(save_act, &QAction::triggered, this, &BlockStudioWidget::showSaveFxPresetDialog);

    QAction* import_act = fx_presets_menu_->addAction(QStringLiteral("Import Preset File..."));
    import_act->setToolTip(QStringLiteral("Load a .mfx.json FX Chain Preset from any location (Replace)"));
    connect(import_act, &QAction::triggered, this, &BlockStudioWidget::importFxPresetInteractive);

    QAction* export_act = fx_presets_menu_->addAction(QStringLiteral("Export Preset File..."));
    export_act->setToolTip(QStringLiteral("Save the current FX chain as a .mfx.json file to any location"));
    connect(export_act, &QAction::triggered, this, &BlockStudioWidget::exportFxPresetInteractive);

    fx_presets_menu_->addSeparator();
    QAction* install_act = fx_presets_menu_->addAction(QStringLiteral("Install Starter Presets (12 Presets)"));
    install_act->setToolTip(QStringLiteral("Copy 12 built-in Jazz, City Pop, Funk, Electronica, Pop, Ballad, and Cinematic presets without overwriting existing files"));
    connect(install_act, &QAction::triggered, this, [this] {
        const int count = installStarterFxPresets();
        emit statusMessageRequested(
            QStringLiteral("Installed %1 starter FX preset(s) to %2")
                .arg(count)
                .arg(fxPresetDirectory()),
            3500);
    });
}

void BlockStudioWidget::showSaveFxPresetDialog() {
    const MidiBlock* blk = selected_block_id_.isEmpty()
                               ? nullptr
                               : song_.findBlock(selected_block_id_.toStdString());
    if (!blk) {
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Save FX Chain Preset"));
    auto* form = new QFormLayout(&dlg);

    auto* name_edit = new QLineEdit(QString::fromStdString(blk->name), &dlg);
    name_edit->setToolTip(QStringLiteral("Display name for this FX Chain Preset"));

    auto* cat_combo = new QComboBox(&dlg);
    cat_combo->setEditable(true);
    cat_combo->addItems({
        QStringLiteral("Jazz"),
        QStringLiteral("CityPop"),
        QStringLiteral("Funk"),
        QStringLiteral("Electronica"),
        QStringLiteral("User"),
    });
    cat_combo->setCurrentText(QStringLiteral("User"));
    cat_combo->setToolTip(QStringLiteral("Category subfolder under the FX Presets Folder"));

    auto* desc_edit = new QLineEdit(QString::fromStdString(blk->description), &dlg);
    desc_edit->setToolTip(QStringLiteral("Optional description of the FX chain"));

    auto* tags_edit = new QLineEdit(formatTagsString(blk->tags), &dlg);
    tags_edit->setPlaceholderText(QStringLiteral("e.g. chords, warm, Rhodes"));
    tags_edit->setToolTip(QStringLiteral("Comma-separated search tags"));

    form->addRow(QStringLiteral("Name:"), name_edit);
    form->addRow(QStringLiteral("Category:"), cat_combo);
    form->addRow(QStringLiteral("Description:"), desc_edit);
    form->addRow(QStringLiteral("Tags:"), tags_edit);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    if (auto* save_btn = buttons->button(QDialogButtonBox::Save)) {
        save_btn->setToolTip(QStringLiteral("Write this preset as a .mfx.json file"));
    }
    if (auto* cancel_btn = buttons->button(QDialogButtonBox::Cancel)) {
        cancel_btn->setToolTip(QStringLiteral("Cancel saving preset"));
    }
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const QString preset_name = name_edit->text().trimmed();
    if (preset_name.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Invalid Name"),
                             QStringLiteral("Preset name cannot be empty."));
        return;
    }
    const QString category = cat_combo->currentText().trimmed().isEmpty()
                                 ? QStringLiteral("User")
                                 : cat_combo->currentText().trimmed();
    const QString cat_dir = QDir(fxPresetDirectory()).filePath(sanitizePresetFileStem(category));
    const QString file_path = QDir(cat_dir).filePath(sanitizePresetFileStem(preset_name) + QStringLiteral(".mfx.json"));

    if (QFileInfo::exists(file_path)) {
        const auto btn = QMessageBox::question(
            this, QStringLiteral("Overwrite Preset"),
            QStringLiteral("Preset '%1' already exists. Overwrite it?").arg(file_path));
        if (btn != QMessageBox::Yes) {
            return;
        }
    }

    const QStringList tags = tags_edit->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (saveFxPresetToFile(file_path, preset_name, category, desc_edit->text(), tags)) {
        emit statusMessageRequested(
            QStringLiteral("Saved FX preset '%1'").arg(preset_name), 3000);
    } else {
        emit statusMessageRequested(
            QStringLiteral("Failed to save FX preset '%1'").arg(preset_name), 4000);
    }
}

void BlockStudioWidget::importFxPresetInteractive() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("Import FX Chain Preset"),
        fxPresetDirectory(),
        QStringLiteral("midiseq FX Presets (*.mfx.json);;JSON Files (*.json);;All Files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QStringList skipped;
    if (!loadFxPresetFromFile(path, false, &skipped)) {
        QMessageBox::warning(this, QStringLiteral("Import Failed"),
                             QStringLiteral("Could not load FX preset from:\n%1").arg(path));
    }
}

void BlockStudioWidget::exportFxPresetInteractive() {
    const MidiBlock* blk = selected_block_id_.isEmpty()
                               ? nullptr
                               : song_.findBlock(selected_block_id_.toStdString());
    if (!blk) {
        return;
    }
    const QString default_path = QDir(fxPresetDirectory()).filePath(
        sanitizePresetFileStem(QString::fromStdString(blk->name)) + QStringLiteral(".mfx.json"));
    QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("Export FX Chain Preset"),
        default_path,
        QStringLiteral("midiseq FX Presets (*.mfx.json);;JSON Files (*.json)"));
    if (path.isEmpty()) {
        return;
    }
    if (!path.endsWith(QStringLiteral(".mfx.json"), Qt::CaseInsensitive) &&
        !path.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
        path += QStringLiteral(".mfx.json");
    }
    QStringList blk_tags;
    blk_tags.reserve(static_cast<int>(blk->tags.size()));
    for (const auto& t : blk->tags) {
        blk_tags.push_back(QString::fromStdString(t));
    }
    if (saveFxPresetToFile(path,
                           QString::fromStdString(blk->name),
                           QStringLiteral("User"),
                           QString::fromStdString(blk->description),
                           blk_tags)) {
        emit statusMessageRequested(
            QStringLiteral("Exported FX preset to %1").arg(QFileInfo(path).fileName()), 3000);
    } else {
        QMessageBox::warning(this, QStringLiteral("Export Failed"),
                             QStringLiteral("Could not write FX preset to:\n%1").arg(path));
    }
}

}  // namespace midiseq::gui
