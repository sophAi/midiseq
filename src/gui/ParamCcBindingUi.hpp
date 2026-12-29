#pragma once

#include "midiseq/MidiProcessor.hpp"

#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QString>

#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QPlainTextEdit;
class QSpinBox;

namespace midiseq::gui {

// Clickable parameter name label placed in QFormLayout left column.
// Left-click opens CcBindingDialog; right-click offers quick CC50-CC60 bind/unbind.
class ParamBindLabel : public QLabel {
    Q_OBJECT

public:
    explicit ParamBindLabel(const QString& param_id,
                            const QString& base_text,
                            QWidget* parent = nullptr);

    QString paramId() const noexcept { return param_id_; }
    QString baseText() const noexcept { return base_text_; }
    bool isBound() const noexcept { return is_bound_; }
    void setBinding(const CcParamBinding* binding, const ProcessorParamSpec* spec);

signals:
    void clicked(const QString& param_id, const QPoint& global_pos);
    void quickBindRequested(const QString& param_id, int cc_number);  // -1 = unbind

protected:
    void mousePressEvent(QMouseEvent* ev) override;
    void contextMenuEvent(QContextMenuEvent* ev) override;

private:
    QString param_id_;
    QString base_text_;
    bool is_bound_ = false;
};

// Compact [CC] / [CC52] button placed immediately next to CheckBox parameters (Scheme C2).
class CheckBoxCcButton : public QPushButton {
    Q_OBJECT

public:
    explicit CheckBoxCcButton(const QString& param_id,
                              const QString& param_label,
                              QWidget* parent = nullptr);

    QString paramId() const noexcept { return param_id_; }
    bool isBound() const noexcept { return is_bound_; }
    void setBinding(const CcParamBinding* binding, const ProcessorParamSpec* spec);

signals:
    void clickedWithPos(const QString& param_id, const QPoint& global_pos);
    void quickBindRequested(const QString& param_id, int cc_number);  // -1 = unbind

protected:
    void contextMenuEvent(QContextMenuEvent* ev) override;

private:
    QString param_id_;
    QString param_label_;
    bool is_bound_ = false;
};

// Modal popover dialog for assigning/editing a Dummy CC binding for one FX parameter.
class CcBindingDialog : public QDialog {
    Q_OBJECT

public:
    enum class ResultAction : uint8_t {
        Cancel = 0,
        Apply = 1,
        Unbind = 2
    };

    explicit CcBindingDialog(const QString& fx_display_name,
                             const ProcessorParamSpec& spec,
                             const CcParamBinding* existing_binding,
                             const std::vector<MatrixBindingEntry>& block_matrix,
                             QWidget* parent = nullptr);

    ResultAction resultAction() const noexcept { return action_; }
    CcParamBinding resultBinding() const;

private:
    void buildUi(const QString& fx_display_name,
                 const CcParamBinding* existing_binding,
                 const std::vector<MatrixBindingEntry>& block_matrix);
    void updateModeUi();
    void updatePreview();

    ProcessorParamSpec spec_;
    ResultAction action_ = ResultAction::Cancel;
    bool has_existing_ = false;

    QComboBox* cc_combo_ = nullptr;
    QSpinBox* custom_cc_spin_ = nullptr;
    QCheckBox* enabled_check_ = nullptr;

    // Combo / Numeric mode controls
    QComboBox* mode_combo_ = nullptr;
    QDoubleSpinBox* out_min_spin_ = nullptr;
    QDoubleSpinBox* out_max_spin_ = nullptr;
    QPlainTextEdit* combo_preview_ = nullptr;

    // CheckBox controls
    QCheckBox* invert_check_ = nullptr;

    QLabel* summary_label_ = nullptr;
    QPushButton* apply_btn_ = nullptr;
    QPushButton* unbind_btn_ = nullptr;
    QPushButton* cancel_btn_ = nullptr;
};

}  // namespace midiseq::gui
