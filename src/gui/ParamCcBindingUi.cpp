#include "ParamCcBindingUi.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace midiseq::gui {

namespace {

constexpr int kCcDataNone = -1;
constexpr int kCcDataCustom = -2;

QString cleanLabelNoColon(const QString& text) {
    QString out = text.trimmed();
    while (out.endsWith(QLatin1Char(':'))) {
        out.chop(1);
    }
    return out;
}

void showQuickCcContextMenu(QWidget* owner,
                            const QString& param_id,
                            bool is_bound,
                            const QPoint& global_pos,
                            const std::function<void(const QString&, const QPoint&)>& on_open_editor,
                            const std::function<void(const QString&, int)>& on_quick_bind) {
    QMenu menu(owner);
    auto* edit_act = menu.addAction(QStringLiteral("Configure Dummy CC..."));
    menu.addSeparator();
    for (int cc = 50; cc <= 60; ++cc) {
        auto* act = menu.addAction(QStringLiteral("Quick Bind CC%1").arg(cc));
        act->setData(cc);
    }
    QAction* unbind_act = nullptr;
    if (is_bound) {
        menu.addSeparator();
        unbind_act = menu.addAction(QStringLiteral("Unbind CC"));
    }
    QAction* chosen = menu.exec(global_pos);
    if (!chosen) {
        return;
    }
    if (chosen == edit_act) {
        on_open_editor(param_id, global_pos);
    } else if (chosen == unbind_act) {
        on_quick_bind(param_id, -1);
    } else if (chosen->data().isValid()) {
        on_quick_bind(param_id, chosen->data().toInt());
    }
}

QString formatBindingTooltip(const QString& label,
                             const CcParamBinding* binding,
                             const ProcessorParamSpec* spec) {
    const QString name = cleanLabelNoColon(label);
    if (!binding) {
        return QStringLiteral(
            "Click to assign a Dummy CC to '%1' (Right-click for quick CC50-CC60 bind)")
            .arg(name);
    }
    QString rule = QStringLiteral("CC%1").arg(binding->cc_number);
    if (spec) {
        rule += QStringLiteral(" -> %1").arg(QString::fromStdString(formatCcBindingRule(*spec, *binding)));
    }
    if (!binding->enabled) {
        rule += QStringLiteral(" [Bypassed]");
    }
    return QStringLiteral("%1: %2\nClick to edit mapping, right-click for quick bind/unbind")
        .arg(name, rule);
}

}  // namespace

// ---------------------------------------------------------------------------
// ParamBindLabel
// ---------------------------------------------------------------------------
ParamBindLabel::ParamBindLabel(const QString& param_id,
                               const QString& base_text,
                               QWidget* parent)
    : QLabel(base_text, parent),
      param_id_(param_id),
      base_text_(base_text) {
    setCursor(Qt::PointingHandCursor);
    setBinding(nullptr, nullptr);
}

void ParamBindLabel::setBinding(const CcParamBinding* binding, const ProcessorParamSpec* spec) {
    is_bound_ = (binding != nullptr);
    if (!binding) {
        setText(base_text_);
        setStyleSheet(QStringLiteral(
            "QLabel { color: #222; padding: 1px 2px; border-radius: 2px; }"
            "QLabel:hover { color: #0277bd; text-decoration: underline; }"));
    } else {
        const QString clean = cleanLabelNoColon(base_text_);
        const QString suffix = base_text_.endsWith(QLatin1Char(':')) ? QStringLiteral(":") : QString();
        setText(QStringLiteral("%1 [CC%2]%3").arg(clean).arg(binding->cc_number).arg(suffix));
        if (binding->enabled) {
            setStyleSheet(QStringLiteral(
                "QLabel { color: #01579b; font-weight: bold; background-color: #e1f5fe; "
                "border: 1px solid #81d4fa; border-radius: 3px; padding: 1px 4px; }"
                "QLabel:hover { background-color: #b3e5fc; }"));
        } else {
            setStyleSheet(QStringLiteral(
                "QLabel { color: #666; font-style: italic; background-color: #eceff1; "
                "border: 1px solid #b0bec5; border-radius: 3px; padding: 1px 4px; }"));
        }
    }
    setToolTip(formatBindingTooltip(base_text_, binding, spec));
}

void ParamBindLabel::mousePressEvent(QMouseEvent* ev) {
    if (ev->button() == Qt::LeftButton) {
        emit clicked(param_id_, ev->globalPosition().toPoint());
        ev->accept();
        return;
    }
    QLabel::mousePressEvent(ev);
}

void ParamBindLabel::contextMenuEvent(QContextMenuEvent* ev) {
    showQuickCcContextMenu(
        this, param_id_, is_bound_, ev->globalPos(),
        [this](const QString& pid, const QPoint& pos) { emit clicked(pid, pos); },
        [this](const QString& pid, int cc) { emit quickBindRequested(pid, cc); });
    ev->accept();
}

// ---------------------------------------------------------------------------
// CheckBoxCcButton
// ---------------------------------------------------------------------------
CheckBoxCcButton::CheckBoxCcButton(const QString& param_id,
                                   const QString& param_label,
                                   QWidget* parent)
    : QPushButton(QStringLiteral("CC"), parent),
      param_id_(param_id),
      param_label_(param_label) {
    setObjectName(QStringLiteral("paramCcBtn_%1").arg(param_id));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::ClickFocus);
    setFixedHeight(20);
    setMinimumWidth(36);
    setBinding(nullptr, nullptr);
    connect(this, &QPushButton::clicked, this, [this] {
        emit clickedWithPos(param_id_, mapToGlobal(rect().bottomLeft()));
    });
}

void CheckBoxCcButton::setBinding(const CcParamBinding* binding, const ProcessorParamSpec* spec) {
    is_bound_ = (binding != nullptr);
    if (!binding) {
        setText(QStringLiteral("CC"));
        setStyleSheet(QStringLiteral(
            "QPushButton { font-size: 10px; color: #546e7a; background: #f5f7f9; "
            "border: 1px solid #cfd8dc; border-radius: 3px; padding: 0px 4px; }"
            "QPushButton:hover { color: #01579b; border-color: #4fc3f7; background: #e1f5fe; }"));
    } else {
        setText(QStringLiteral("CC%1").arg(binding->cc_number));
        if (binding->enabled) {
            setStyleSheet(QStringLiteral(
                "QPushButton { font-size: 10px; font-weight: bold; color: #01579b; "
                "background: #e1f5fe; border: 1px solid #29b6f6; border-radius: 3px; padding: 0px 5px; }"
                "QPushButton:hover { background: #b3e5fc; }"));
        } else {
            setStyleSheet(QStringLiteral(
                "QPushButton { font-size: 10px; font-style: italic; color: #666; "
                "background: #eceff1; border: 1px solid #b0bec5; border-radius: 3px; padding: 0px 5px; }"));
        }
    }
    setToolTip(formatBindingTooltip(param_label_, binding, spec));
}

void CheckBoxCcButton::contextMenuEvent(QContextMenuEvent* ev) {
    showQuickCcContextMenu(
        this, param_id_, is_bound_, ev->globalPos(),
        [this](const QString& pid, const QPoint& pos) { emit clickedWithPos(pid, pos); },
        [this](const QString& pid, int cc) { emit quickBindRequested(pid, cc); });
    ev->accept();
}

// ---------------------------------------------------------------------------
// CcBindingDialog
// ---------------------------------------------------------------------------
CcBindingDialog::CcBindingDialog(const QString& fx_display_name,
                                 const ProcessorParamSpec& spec,
                                 const CcParamBinding* existing_binding,
                                 const std::vector<MatrixBindingEntry>& block_matrix,
                                 QWidget* parent)
    : QDialog(parent),
      spec_(spec),
      has_existing_(existing_binding != nullptr) {
    setObjectName(QStringLiteral("ccBindingDialog"));
    setWindowTitle(QStringLiteral("Dummy CC Mapping — %1").arg(QString::fromStdString(spec_.label)));
    setModal(true);
    setMinimumWidth(380);
    buildUi(fx_display_name, existing_binding, block_matrix);
    updateModeUi();
    updatePreview();
}

void CcBindingDialog::buildUi(const QString& fx_display_name,
                              const CcParamBinding* existing_binding,
                              const std::vector<MatrixBindingEntry>& block_matrix) {
    const CcParamBinding initial = existing_binding
                                       ? *existing_binding
                                       : defaultBindingForSpec(spec_, 50);

    auto* root = new QVBoxLayout(this);
    root->setSpacing(10);

    auto* hdr = new QLabel(
        QStringLiteral("<b>%1</b> — %2 (%3)")
            .arg(fx_display_name,
                 QString::fromStdString(spec_.label),
                 spec_.kind == ParamControlKind::Combo
                     ? QStringLiteral("Dropdown")
                     : (spec_.kind == ParamControlKind::CheckBox
                            ? QStringLiteral("CheckBox")
                            : QStringLiteral("Numeric"))),
        this);
    root->addWidget(hdr);

    auto* form = new QFormLayout();
    form->setSpacing(8);

    // Dummy CC selector (None, CC50..CC60 annotated with existing targets, Custom...)
    auto* cc_row = new QHBoxLayout();
    cc_combo_ = new QComboBox(this);
    cc_combo_->setObjectName(QStringLiteral("ccBindingCcCombo"));
    cc_combo_->setToolTip(QStringLiteral("Choose a Dummy CC number (CC50-CC60 recommended, or Custom CC 0-127)"));
    cc_combo_->addItem(QStringLiteral("None (Unbound)"), kCcDataNone);
    for (int cc = 50; cc <= 60; ++cc) {
        QStringList targets;
        for (const auto& entry : block_matrix) {
            if (entry.binding.cc_number == cc) {
                targets.push_back(QStringLiteral("%1.%2")
                                      .arg(QString::fromStdString(entry.stage_name),
                                           QString::fromStdString(entry.spec.label)));
            }
        }
        QString text = QStringLiteral("CC%1").arg(cc);
        if (!targets.isEmpty()) {
            const QString summary = (targets.size() == 1)
                                        ? targets.first()
                                        : QStringLiteral("%1 (+%2)").arg(targets.first()).arg(targets.size() - 1);
            text += QStringLiteral("  [%1]").arg(summary);
        }
        cc_combo_->addItem(text, cc);
    }
    cc_combo_->addItem(QStringLiteral("Custom CC..."), kCcDataCustom);

    custom_cc_spin_ = new QSpinBox(this);
    custom_cc_spin_->setObjectName(QStringLiteral("ccBindingCustomSpin"));
    custom_cc_spin_->setRange(0, 127);
    custom_cc_spin_->setValue(initial.cc_number);
    custom_cc_spin_->setPrefix(QStringLiteral("CC"));
    custom_cc_spin_->setToolTip(QStringLiteral("Enter a custom MIDI CC number (0-127)"));

    if (initial.cc_number >= 50 && initial.cc_number <= 60) {
        const int idx = cc_combo_->findData(static_cast<int>(initial.cc_number));
        cc_combo_->setCurrentIndex(idx >= 0 ? idx : 1);
    } else {
        const int cidx = cc_combo_->findData(kCcDataCustom);
        cc_combo_->setCurrentIndex(cidx >= 0 ? cidx : 1);
    }

    cc_row->addWidget(cc_combo_, 1);
    cc_row->addWidget(custom_cc_spin_);
    form->addRow(QStringLiteral("Dummy CC:"), cc_row);

    enabled_check_ = new QCheckBox(QStringLiteral("Enable modulation binding"), this);
    enabled_check_->setObjectName(QStringLiteral("ccBindingEnabledCheck"));
    enabled_check_->setChecked(initial.enabled);
    enabled_check_->setToolTip(QStringLiteral("Temporarily bypass this CC mapping without deleting it"));
    form->addRow(QString(), enabled_check_);

    if (spec_.kind == ParamControlKind::Combo) {
        mode_combo_ = new QComboBox(this);
        mode_combo_->setObjectName(QStringLiteral("ccBindingModeCombo"));
        mode_combo_->addItem(QStringLiteral("Direct (CC 0..N-1 = option index)"),
                             static_cast<int>(CcMapMode::Direct));
        mode_combo_->addItem(QStringLiteral("Stepped (0..127 evenly divided)"),
                             static_cast<int>(CcMapMode::Stepped));
        const int midx = mode_combo_->findData(static_cast<int>(initial.mode));
        mode_combo_->setCurrentIndex(midx >= 0 ? midx : 0);
        mode_combo_->setToolTip(QStringLiteral("Choose how CC values (0-127) select dropdown items"));
        form->addRow(QStringLiteral("Mapping Mode:"), mode_combo_);

        combo_preview_ = new QPlainTextEdit(this);
        combo_preview_->setReadOnly(true);
        combo_preview_->setMaximumHeight(130);
        combo_preview_->setStyleSheet(QStringLiteral("font-family: monospace; font-size: 11px;"));
        combo_preview_->setToolTip(QStringLiteral("Value-to-option lookup table for this dropdown parameter"));
        form->addRow(QStringLiteral("Value Guide:"), combo_preview_);
        connect(mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this] { updatePreview(); });
    } else if (spec_.kind == ParamControlKind::Numeric) {
        mode_combo_ = new QComboBox(this);
        mode_combo_->setObjectName(QStringLiteral("ccBindingModeCombo"));
        mode_combo_->addItem(QStringLiteral("Linear (0..127 -> Out Min..Max)"),
                             static_cast<int>(CcMapMode::Linear));
        mode_combo_->addItem(QStringLiteral("Direct (clamped raw CC value)"),
                             static_cast<int>(CcMapMode::Direct));
        const int midx = mode_combo_->findData(static_cast<int>(initial.mode));
        mode_combo_->setCurrentIndex(midx >= 0 ? midx : 0);
        mode_combo_->setToolTip(QStringLiteral("Choose linear scaling or direct raw CC value mapping"));
        form->addRow(QStringLiteral("Mapping Mode:"), mode_combo_);

        out_min_spin_ = new QDoubleSpinBox(this);
        out_min_spin_->setObjectName(QStringLiteral("ccBindingOutMinSpin"));
        out_min_spin_->setRange(spec_.min_val, spec_.max_val);
        out_min_spin_->setDecimals(spec_.is_integer ? 0 : 2);
        out_min_spin_->setValue(std::clamp(initial.out_min, spec_.min_val, spec_.max_val));
        out_min_spin_->setToolTip(QStringLiteral("Parameter value produced when CC = 0 (can exceed Out Max to invert)"));

        out_max_spin_ = new QDoubleSpinBox(this);
        out_max_spin_->setObjectName(QStringLiteral("ccBindingOutMaxSpin"));
        out_max_spin_->setRange(spec_.min_val, spec_.max_val);
        out_max_spin_->setDecimals(spec_.is_integer ? 0 : 2);
        out_max_spin_->setValue(std::clamp(initial.out_max, spec_.min_val, spec_.max_val));
        out_max_spin_->setToolTip(QStringLiteral("Parameter value produced when CC = 127"));

        auto* mm_row = new QHBoxLayout();
        mm_row->addWidget(out_min_spin_);
        mm_row->addWidget(new QLabel(QStringLiteral("→"), this));
        mm_row->addWidget(out_max_spin_);
        form->addRow(QStringLiteral("Output Range:"), mm_row);

        connect(mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this] { updateModeUi(); updatePreview(); });
        connect(out_min_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, [this] { updatePreview(); });
        connect(out_max_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, [this] { updatePreview(); });
    } else {
        invert_check_ = new QCheckBox(QStringLiteral("Invert polarity (CC >= 64 OFF / < 64 ON)"), this);
        invert_check_->setObjectName(QStringLiteral("ccBindingInvertCheck"));
        invert_check_->setChecked(initial.invert);
        invert_check_->setToolTip(QStringLiteral("Invert the MIDI switch threshold (64) for this checkbox"));
        form->addRow(QStringLiteral("Switch Rule:"), new QLabel(QStringLiteral("Standard: CC >= 64 ON, < 64 OFF"), this));
        form->addRow(QString(), invert_check_);
        connect(invert_check_, &QCheckBox::toggled, this, [this] { updatePreview(); });
    }

    root->addLayout(form);

    summary_label_ = new QLabel(this);
    summary_label_->setWordWrap(true);
    summary_label_->setStyleSheet(QStringLiteral("color: #01579b; font-family: monospace; font-size: 11px;"));
    root->addWidget(summary_label_);

    auto* btns = new QHBoxLayout();
    unbind_btn_ = new QPushButton(QStringLiteral("Unbind"), this);
    unbind_btn_->setObjectName(QStringLiteral("ccBindingUnbindBtn"));
    unbind_btn_->setEnabled(has_existing_);
    unbind_btn_->setToolTip(QStringLiteral("Remove the Dummy CC binding from this parameter"));
    cancel_btn_ = new QPushButton(QStringLiteral("Cancel"), this);
    cancel_btn_->setToolTip(QStringLiteral("Close without modifying CC bindings"));
    apply_btn_ = new QPushButton(QStringLiteral("Apply"), this);
    apply_btn_->setObjectName(QStringLiteral("ccBindingApplyBtn"));
    apply_btn_->setDefault(true);
    apply_btn_->setToolTip(QStringLiteral("Save this Dummy CC binding onto the FX parameter (Undoable)"));
    btns->addWidget(unbind_btn_);
    btns->addStretch(1);
    btns->addWidget(cancel_btn_);
    btns->addWidget(apply_btn_);
    root->addLayout(btns);

    connect(cc_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { updateModeUi(); updatePreview(); });
    connect(custom_cc_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this] { updatePreview(); });
    connect(apply_btn_, &QPushButton::clicked, this, [this] {
        if (cc_combo_->currentData().toInt() == kCcDataNone) {
            action_ = has_existing_ ? ResultAction::Unbind : ResultAction::Cancel;
        } else {
            action_ = ResultAction::Apply;
        }
        accept();
    });
    connect(unbind_btn_, &QPushButton::clicked, this, [this] {
        action_ = ResultAction::Unbind;
        accept();
    });
    connect(cancel_btn_, &QPushButton::clicked, this, [this] {
        action_ = ResultAction::Cancel;
        reject();
    });
}

void CcBindingDialog::updateModeUi() {
    const int data = cc_combo_ ? cc_combo_->currentData().toInt() : kCcDataNone;
    const bool is_custom = (data == kCcDataCustom);
    const bool is_bound = (data != kCcDataNone);
    if (custom_cc_spin_) {
        custom_cc_spin_->setVisible(is_custom);
        custom_cc_spin_->setEnabled(is_custom);
    }
    if (enabled_check_) {
        enabled_check_->setEnabled(is_bound);
    }
    if (spec_.kind == ParamControlKind::Numeric && mode_combo_ && out_min_spin_ && out_max_spin_) {
        const bool is_linear = (static_cast<CcMapMode>(mode_combo_->currentData().toInt()) == CcMapMode::Linear);
        out_min_spin_->setEnabled(is_bound && is_linear);
        out_max_spin_->setEnabled(is_bound && is_linear);
    } else if (spec_.kind == ParamControlKind::Combo && mode_combo_) {
        mode_combo_->setEnabled(is_bound);
    } else if (spec_.kind == ParamControlKind::CheckBox && invert_check_) {
        invert_check_->setEnabled(is_bound);
    }
}

void CcBindingDialog::updatePreview() {
    const int data = cc_combo_ ? cc_combo_->currentData().toInt() : kCcDataNone;
    if (data == kCcDataNone) {
        if (summary_label_) {
            summary_label_->setText(QStringLiteral("Unbound — parameter uses its static FX setting."));
        }
        return;
    }
    const CcParamBinding b = resultBinding();
    if (summary_label_) {
        summary_label_->setText(
            QStringLiteral("CC%1 -> %2")
                .arg(b.cc_number)
                .arg(QString::fromStdString(formatCcBindingRule(spec_, b))));
    }
    if (combo_preview_ && spec_.kind == ParamControlKind::Combo) {
        const int n = static_cast<int>(spec_.combo_items.size());
        QStringList lines;
        if (b.mode == CcMapMode::Stepped && n > 0) {
            for (int i = 0; i < n; ++i) {
                const int lo = (i * 128 + n - 1) / n;
                const int hi = ((i + 1) * 128 - 1) / n;
                lines.push_back(QStringLiteral("CC %1..%2 -> %3")
                                    .arg(lo, 3)
                                    .arg(std::clamp(hi, lo, 127), 3)
                                    .arg(QString::fromStdString(spec_.combo_items[static_cast<size_t>(i)])));
            }
        } else {
            for (int i = 0; i < n; ++i) {
                lines.push_back(QStringLiteral("CC %1 -> %2")
                                    .arg(i, 3)
                                    .arg(QString::fromStdString(spec_.combo_items[static_cast<size_t>(i)])));
            }
        }
        combo_preview_->setPlainText(lines.join(QLatin1Char('\n')));
    }
}

CcParamBinding CcBindingDialog::resultBinding() const {
    CcParamBinding b = defaultBindingForSpec(spec_, 50);
    const int data = cc_combo_ ? cc_combo_->currentData().toInt() : 50;
    if (data == kCcDataCustom && custom_cc_spin_) {
        b.cc_number = static_cast<uint8_t>(std::clamp(custom_cc_spin_->value(), 0, 127));
    } else if (data >= 0 && data <= 127) {
        b.cc_number = static_cast<uint8_t>(data);
    }
    b.enabled = enabled_check_ ? enabled_check_->isChecked() : true;
    if (mode_combo_) {
        b.mode = static_cast<CcMapMode>(mode_combo_->currentData().toInt());
    }
    if (out_min_spin_) b.out_min = out_min_spin_->value();
    if (out_max_spin_) b.out_max = out_max_spin_->value();
    if (invert_check_) b.invert = invert_check_->isChecked();
    return b;
}

}  // namespace midiseq::gui
