#pragma once

#include "midiseq/Song.hpp"

#include <QDialog>
#include <QHash>
#include <QPoint>
#include <QString>

#include <array>
#include <cstddef>
#include <functional>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTextBrowser;
class QUndoStack;

namespace midiseq::gui {

class CheckBoxCcButton;
class ModPreviewWidget;
class ParamBindLabel;

// Modeless floating DAW-style editor window for a single MIDI Insert FX slot
// inside a MidiBlock's ProcessorChain.
// Binds safely by (block_id, stage_index) so deletions/undos never dangle.
class ProcessorEditorDialog : public QDialog {
    Q_OBJECT

public:
    using BlockEditedCallback = std::function<void(const QString&)>;

    explicit ProcessorEditorDialog(Song& song,
                                   QUndoStack* undo_stack,
                                   BlockEditedCallback on_block_edited,
                                   QWidget* parent = nullptr);

    void openForProcessor(const QString& block_id, size_t stage_index);
    void refreshFromSong();
    void showHelpDialog();
    void refreshHelpFont();

    static constexpr int kMinHelpFontPx = 11;
    static constexpr int kMaxHelpFontPx = 28;
    static constexpr int kDefaultHelpFontPx = 15;
    static int helpFontSizePx();
    static void setHelpFontSizePx(int px, bool persist = true);
    static void resetHelpFontSize(bool persist = true);

    QString blockId() const noexcept { return block_id_; }
    size_t stageIndex() const noexcept { return stage_index_; }
    QPushButton* helpButton() const noexcept { return help_btn_; }
    QDialog* helpDialog() const noexcept { return help_dialog_; }
    QTextBrowser* helpBrowser() const noexcept { return help_browser_; }

    // Dummy-CC parameter binding API (shared by BlockCcMatrixDialog & tests).
    bool setParameterCcBindingProgrammatic(const QString& param_id, const CcParamBinding& binding);
    bool removeParameterCcBindingProgrammatic(const QString& param_id);
    void openCcBindingEditorForStage(size_t stage_index, const QString& param_id);
    ParamBindLabel* paramBindLabel(const QString& fx_type, const QString& param_id) const;
    CheckBoxCcButton* checkBoxCcButton(const QString& fx_type, const QString& param_id) const;

protected:
    void keyPressEvent(QKeyEvent* ev) override;
    void hideEvent(QHideEvent* ev) override;

private:
    void buildUi();
    void loadCurrentProcessor();
    void refreshCcBindingBadges();
    ParamBindLabel* makeBindLabel(const QString& fx_type,
                                  const QString& param_id,
                                  const QString& label_text,
                                  QWidget* parent);
    void addBindableRow(QFormLayout* form,
                        const QString& fx_type,
                        const QString& param_id,
                        const QString& label_text,
                        QWidget* field_widget);
    CheckBoxCcButton* makeBindCheckBtn(const QString& fx_type,
                                       const QString& param_id,
                                       const QString& label,
                                       QWidget* parent);
    void addBindableCheckRow(QFormLayout* form,
                             const QString& fx_type,
                             const QString& param_id,
                             QCheckBox* check);
    void openCcBindingEditor(const QString& param_id, const QPoint& global_pos);
    void applyQuickCcBinding(const QString& param_id, int cc_number);
    void updateHelpContent();
    void applyMutation(const QString& description);
    void setStepMaskControls(uint16_t mask);
    uint16_t readStepMaskFromButtons() const noexcept;
    void updateChordVariationUiState();
    void updateChordOptimizerUiState();
    void applyChordOptimizerPreset(ChordOptPreset preset);
    void refreshChordOptimizerStats();
    void updateChordProgressionUiState();
    void updateDrumPatternUiState();
    void refreshDrumGridButtons(const DrumPatternParams& p);
    void onDrumGridCellClicked(int voice, int step);
    void onDrumCopyToCustom();
    void onDrumClearCustom();
    void syncEuclideanControlsFromVoice();
    void updateBasslineUiState();
    void refreshBassGridButtons(const BasslineParams& p);
    void onBassModeCellClicked(int step);
    void onBassRoleCellClicked(int step);
    void onBassCopyToCustom();
    void onBassClearCustom();
    void updateRhythmCompUiState();
    void refreshRhythmGridButtons(const RhythmCompParams& p);
    void onRhythmCellClicked(int step);
    void onRhythmCopyToCustom();
    void onRhythmClearCustom();
    void applyGrooveQuickPreset(GrooveSwingGrid grid,
                                int swing_pct,
                                int pocket_ticks,
                                GrooveAccentPreset accent,
                                int accent_depth,
                                int hum_ticks,
                                int hum_vel,
                                const QString& label);
    void updateModulatorUiState();
    void applyModQuickPreset(uint8_t cc_num,
                             ModWaveform wf,
                             ModTriggerMode trig,
                             Tick rate_ticks,
                             uint8_t min_v,
                             uint8_t max_v,
                             int curve_shape,
                             const QString& label);
    void updateNoteEchoUiState();
    void applyEchoQuickPreset(Tick delay_ticks,
                              int repeats,
                              int vel_decay,
                              int gate_scale,
                              int pitch_step,
                              bool quant_scale,
                              int prob_pct,
                              const QString& label);

    Song& song_;
    QUndoStack* undo_stack_ = nullptr;
    BlockEditedCallback on_block_edited_;

    QString block_id_;
    size_t stage_index_ = 0;
    bool reloading_ = false;

    // Header bar
    QCheckBox* enabled_check_ = nullptr;
    QLabel* title_label_ = nullptr;
    QPushButton* help_btn_ = nullptr;
    QDialog* help_dialog_ = nullptr;
    QTextBrowser* help_browser_ = nullptr;
    std::string current_fx_type_;
    QHash<QString, ParamBindLabel*> bind_labels_;
    QHash<QString, CheckBoxCcButton*> bind_cc_btns_;
    QStackedWidget* stack_ = nullptr;

    // Page 0: Empty / invalid slot
    QLabel* empty_label_ = nullptr;

    // Page 1: Scale Quantizer
    QCheckBox* sq_follow_song_ = nullptr;
    QComboBox* sq_root_combo_ = nullptr;
    QComboBox* sq_scale_combo_ = nullptr;

    // Page 2: Chord Generator
    QComboBox* cg_quality_combo_ = nullptr;
    QCheckBox* cg_follow_song_ = nullptr;
    QComboBox* cg_root_combo_ = nullptr;
    QComboBox* cg_scale_combo_ = nullptr;
    QSpinBox* cg_inversion_spin_ = nullptr;
    QCheckBox* cg_drop2_check_ = nullptr;
    QSpinBox* cg_octave_spin_ = nullptr;
    QSpinBox* cg_strum_spin_ = nullptr;
    QCheckBox* cg_strum_down_check_ = nullptr;

    // Page 3: Arpeggiator
    QComboBox* arp_mode_combo_ = nullptr;
    QComboBox* arp_rate_combo_ = nullptr;
    QSpinBox* arp_octaves_spin_ = nullptr;
    QSpinBox* arp_gate_spin_ = nullptr;
    QCheckBox* arp_latch_check_ = nullptr;
    QSpinBox* arp_vel_spin_ = nullptr;
    QSpinBox* arp_seed_spin_ = nullptr;
    QLineEdit* arp_mask_edit_ = nullptr;
    std::array<QPushButton*, 16> arp_step_btns_{};

    // Page 4: Chord Variation
    QComboBox* cv_style_combo_ = nullptr;
    QComboBox* cv_vl_combo_ = nullptr;
    QComboBox* cv_var_combo_ = nullptr;
    QSpinBox* cv_inv_spin_ = nullptr;
    QSpinBox* cv_min_pitch_spin_ = nullptr;
    QSpinBox* cv_max_pitch_spin_ = nullptr;
    QLabel* cv_range_label_ = nullptr;
    QSpinBox* cv_guitar_min_fret_spin_ = nullptr;
    QSpinBox* cv_guitar_max_fret_spin_ = nullptr;
    QSpinBox* cv_cluster_spin_ = nullptr;
    QSpinBox* cv_strum_spin_ = nullptr;
    QCheckBox* cv_strum_down_check_ = nullptr;
    QSpinBox* cv_seed_spin_ = nullptr;

    // Page 5: Chord Progression
    QComboBox* cp_source_combo_ = nullptr;
    QComboBox* cp_trigger_combo_ = nullptr;
    QComboBox* cp_preset_combo_ = nullptr;
    QLineEdit* cp_custom_edit_ = nullptr;
    QLabel* cp_preview_label_ = nullptr;
    QCheckBox* cp_follow_song_check_ = nullptr;
    QComboBox* cp_root_combo_ = nullptr;
    QComboBox* cp_scale_combo_ = nullptr;
    QComboBox* cp_rate_combo_ = nullptr;
    QSpinBox* cp_gate_spin_ = nullptr;
    QSpinBox* cp_octave_spin_ = nullptr;
    QSpinBox* cp_vel_spin_ = nullptr;
    QSpinBox* cp_markov_len_spin_ = nullptr;
    QSpinBox* cp_markov_tension_spin_ = nullptr;
    QSpinBox* cp_seed_spin_ = nullptr;
    QPushButton* cp_roll_btn_ = nullptr;

    // Page 6: Drum Pattern
    QComboBox* dp_source_combo_ = nullptr;
    QComboBox* dp_preset_combo_ = nullptr;
    QComboBox* dp_feel_combo_ = nullptr;
    QComboBox* dp_input_combo_ = nullptr;
    QCheckBox* dp_force_ch10_check_ = nullptr;
    QSpinBox* dp_kick_dens_spin_ = nullptr;
    QSpinBox* dp_snare_dens_spin_ = nullptr;
    QSpinBox* dp_hat_dens_spin_ = nullptr;
    QSpinBox* dp_base_vel_spin_ = nullptr;
    QSpinBox* dp_swing_spin_ = nullptr;
    QSpinBox* dp_ghost_spin_ = nullptr;
    QComboBox* dp_fill_every_combo_ = nullptr;
    QSpinBox* dp_fill_int_spin_ = nullptr;
    QCheckBox* dp_crash_check_ = nullptr;
    QCheckBox* dp_choke_check_ = nullptr;
    QSpinBox* dp_hum_tick_spin_ = nullptr;
    QSpinBox* dp_hum_vel_spin_ = nullptr;
    QSpinBox* dp_seed_spin_ = nullptr;
    QPushButton* dp_roll_btn_ = nullptr;
    QComboBox* dp_euclid_voice_combo_ = nullptr;
    QSpinBox* dp_euclid_steps_spin_ = nullptr;
    QSpinBox* dp_euclid_pulses_spin_ = nullptr;
    QSpinBox* dp_euclid_rot_spin_ = nullptr;
    QPushButton* dp_copy_custom_btn_ = nullptr;
    QPushButton* dp_clear_custom_btn_ = nullptr;
    std::array<QPushButton*, kNumDrumVoices> dp_mute_btns_{};
    std::array<QSpinBox*, kNumDrumVoices> dp_pitch_spins_{};
    std::array<std::array<QPushButton*, 16>, kNumDrumVoices> dp_grid_btns_{};
    std::array<DrumEuclideanVoice, kNumDrumVoices> dp_euclid_cache_{};
    std::array<std::array<uint8_t, 16>, kNumDrumVoices> dp_custom_cache_{};

    // Page 7: Bassline Generator
    QComboBox* bl_source_combo_ = nullptr;
    QComboBox* bl_preset_combo_ = nullptr;
    QCheckBox* bl_follow_song_check_ = nullptr;
    QComboBox* bl_root_combo_ = nullptr;
    QComboBox* bl_scale_combo_ = nullptr;
    QSpinBox* bl_octave_spin_ = nullptr;
    QSpinBox* bl_min_pitch_spin_ = nullptr;
    QSpinBox* bl_max_pitch_spin_ = nullptr;
    QSpinBox* bl_density_spin_ = nullptr;
    QSpinBox* bl_oct_jump_spin_ = nullptr;
    QSpinBox* bl_approach_spin_ = nullptr;
    QSpinBox* bl_ghost_spin_ = nullptr;
    QSpinBox* bl_slide_spin_ = nullptr;
    QSpinBox* bl_gate_spin_ = nullptr;
    QSpinBox* bl_swing_spin_ = nullptr;
    QSpinBox* bl_vel_spin_ = nullptr;
    QSpinBox* bl_accent_boost_spin_ = nullptr;
    QSpinBox* bl_seed_spin_ = nullptr;
    QPushButton* bl_roll_btn_ = nullptr;
    QPushButton* bl_copy_custom_btn_ = nullptr;
    QPushButton* bl_clear_custom_btn_ = nullptr;
    std::array<QPushButton*, 16> bl_mode_btns_{};
    std::array<QPushButton*, 16> bl_role_btns_{};
    std::array<uint8_t, 16> bl_custom_modes_{};
    std::array<uint8_t, 16> bl_custom_roles_{};

    // Page 8: Rhythm Comp / Gate
    QComboBox* rc_source_combo_ = nullptr;
    QComboBox* rc_preset_combo_ = nullptr;
    QComboBox* rc_feel_combo_ = nullptr;
    QComboBox* rc_voicing_split_combo_ = nullptr;
    QComboBox* rc_strum_mode_combo_ = nullptr;
    QSpinBox* rc_strum_ticks_spin_ = nullptr;
    QSpinBox* rc_density_spin_ = nullptr;
    QSpinBox* rc_gate_spin_ = nullptr;
    QSpinBox* rc_ghost_vel_spin_ = nullptr;
    QSpinBox* rc_accent_boost_spin_ = nullptr;
    QSpinBox* rc_swing_spin_ = nullptr;
    QSpinBox* rc_seed_spin_ = nullptr;
    QPushButton* rc_roll_btn_ = nullptr;
    QPushButton* rc_copy_custom_btn_ = nullptr;
    QPushButton* rc_clear_custom_btn_ = nullptr;
    std::array<QPushButton*, 16> rc_step_btns_{};
    std::array<uint8_t, 16> rc_custom_steps_{};

    // Page 9: Groove & Humanizer
    QComboBox* gh_grid_combo_ = nullptr;
    QSpinBox* gh_swing_spin_ = nullptr;
    QSpinBox* gh_pocket_spin_ = nullptr;
    QComboBox* gh_accent_combo_ = nullptr;
    QSpinBox* gh_accent_depth_spin_ = nullptr;
    QSpinBox* gh_hum_tick_spin_ = nullptr;
    QSpinBox* gh_hum_vel_spin_ = nullptr;
    QCheckBox* gh_preserve_chords_check_ = nullptr;
    QSpinBox* gh_seed_spin_ = nullptr;
    QPushButton* gh_roll_btn_ = nullptr;

    // Page 10: MIDI CC Modulator
    QComboBox* mm_cc_preset_combo_ = nullptr;
    QSpinBox* mm_cc_spin_ = nullptr;
    QComboBox* mm_waveform_combo_ = nullptr;
    QComboBox* mm_trigger_combo_ = nullptr;
    QComboBox* mm_rate_combo_ = nullptr;
    QSpinBox* mm_min_spin_ = nullptr;
    QSpinBox* mm_max_spin_ = nullptr;
    QSpinBox* mm_curve_spin_ = nullptr;
    QSpinBox* mm_phase_spin_ = nullptr;
    QComboBox* mm_res_combo_ = nullptr;
    QSpinBox* mm_min_delta_spin_ = nullptr;
    ModPreviewWidget* mm_preview_ = nullptr;
    std::array<uint8_t, 16> mm_step_values_{};

    // Page 11: MIDI Note Echo
    QComboBox* me_delay_combo_ = nullptr;
    QSpinBox* me_repeats_spin_ = nullptr;
    QSpinBox* me_decay_spin_ = nullptr;
    QSpinBox* me_gate_spin_ = nullptr;
    QSpinBox* me_pitch_step_spin_ = nullptr;
    QCheckBox* me_quant_check_ = nullptr;
    QCheckBox* me_follow_song_check_ = nullptr;
    QComboBox* me_root_combo_ = nullptr;
    QComboBox* me_scale_combo_ = nullptr;
    QCheckBox* me_dry_check_ = nullptr;
    QSpinBox* me_prob_spin_ = nullptr;
    QSpinBox* me_swing_spin_ = nullptr;
    QSpinBox* me_seed_spin_ = nullptr;
    QPushButton* me_roll_btn_ = nullptr;

    // Page 12: Chord Optimizer (Whole-Block Viterbi / Cyclic-DP)
    QComboBox* co_preset_combo_ = nullptr;
    QComboBox* co_pool_combo_ = nullptr;
    QComboBox* co_bass_combo_ = nullptr;
    QSpinBox* co_min_pitch_spin_ = nullptr;
    QSpinBox* co_max_pitch_spin_ = nullptr;
    QLabel* co_range_label_ = nullptr;
    QSpinBox* co_center_spin_ = nullptr;
    QLabel* co_center_label_ = nullptr;
    QSpinBox* co_openness_spin_ = nullptr;
    QSpinBox* co_common_tone_spin_ = nullptr;
    QComboBox* co_contour_combo_ = nullptr;
    QCheckBox* co_loop_check_ = nullptr;
    QCheckBox* co_lil_check_ = nullptr;
    QCheckBox* co_keep_top_check_ = nullptr;
    QSpinBox* co_cluster_spin_ = nullptr;
    QLabel* co_stats_label_ = nullptr;
};

}  // namespace midiseq::gui
