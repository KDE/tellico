/***************************************************************************
    Copyright (C) 2003-2026 Robby Stephenson <robby@periapsis.org>
 ***************************************************************************/

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU General Public License as        *
 *   published by the Free Software Foundation; either version 2 of        *
 *   the License or (at your option) version 3 or any later version        *
 *   accepted by the membership of KDE e.V. (or its successor approved     *
 *   by the membership of KDE e.V.), which shall act as a proxy            *
 *   defined in Section 14 of version 3 of the license.                    *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>. *
 *                                                                         *
 ***************************************************************************/

#include "spinbox.h"

#include <QLineEdit>

using Tellico::GUI::SpinBox;

SpinBox::SpinBox(qint64 min_, qint64 max_, QWidget* parent_)
    : QAbstractSpinBox(parent_), m_min(min_), m_max(max_)
{
  setAlignment(Qt::AlignRight);
  // I want to be able to have an empty value at the minimum
  // an empty string just removes the special value, so set white space
  setSpecialValueText(QStringLiteral(" "));
  setValue(0); // initial value, adjusted by limits

  connect(lineEdit(), &QLineEdit::textEdited, this, [this](const QString& text) {
    if(text.isEmpty()) {
      m_value = minimum();
      Q_EMIT valueChanged(m_value);
      Q_EMIT textChanged(QString());
      return;
    }
    bool ok;
    const qint64 val = text.toLongLong(&ok);
    if(ok) {
      lineEdit()->blockSignals(true);
      setValue(val);
      lineEdit()->blockSignals(false);
    }
  });
}

QValidator::State SpinBox::validate(QString& text_, int& pos_) const {
  if(text_.isEmpty() || text_ == QLatin1StringView(" ")) {
    text_.clear();
    pos_ = 0;
    return QValidator::Intermediate;
  }
  if(text_.endsWith(QLatin1Char(' '))) {
    if(pos_ == text_.length()) --pos_;
    text_.chop(1);
  }

  if(text_ == QLatin1StringView("-") && minimum() < 0) {
    return QValidator::Intermediate;
  }

  bool ok;
  const qint64 val = text_.toLongLong(&ok);

  if(!ok) return QValidator::Invalid;

  if(val < m_min || val > m_max) return QValidator::Invalid;
  return QValidator::Acceptable;
}

void SpinBox::stepBy(int steps_) {
  qint64 value;
  if(qAddOverflow(m_value, qint64(steps_), &value)) {
    value = steps_ > 0 ? maximum() : minimum();
  }
  setValue(value);
}

void SpinBox::setValue(qint64 val_) {
  if(val_ < m_min) val_ = m_min;
  if(val_ > m_max) val_ = m_max;

  const bool valChanged = m_value != val_;
  m_value = val_;

  const auto oldText = lineEdit()->text();
  if(m_value == m_min) {
    lineEdit()->setText(specialValueText());
  } else {
    const QString textVal = QString::number(m_value);
    lineEdit()->setText(textVal);
  }

  if(valChanged) {
    Q_EMIT valueChanged(m_value);
  }
  if(oldText != lineEdit()->text()) {
    Q_EMIT textChanged(lineEdit()->text());
  }
}

void SpinBox::setMinimum(qint64 min_) {
  m_min = min_;
  if(m_max < m_min) m_max = m_min;
  setValue(m_value);
}

void SpinBox::setMaximum(qint64 max_) {
  m_max = max_;
  if(m_min > m_max) m_min = m_max;
  setValue(m_value);
}

QString SpinBox::cleanText() const {
  return lineEdit()->text().trimmed();
}

void SpinBox::clear() {
  setValue(minimum());
  QAbstractSpinBox::clear();
}

QAbstractSpinBox::StepEnabled SpinBox::stepEnabled() const {
  QAbstractSpinBox::StepEnabled flags = QAbstractSpinBox::StepNone;
  if (m_value > m_min) flags |= QAbstractSpinBox::StepDownEnabled;
  if (m_value < m_max) flags |= QAbstractSpinBox::StepUpEnabled;
  return flags;
}
