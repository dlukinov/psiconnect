#pragma once

#include <QDialog>
#include <QMap>
#include <QVector>

class OrganizerEntry;

QT_BEGIN_NAMESPACE
class QLineEdit;
class QPlainTextEdit;
class QDateTimeEdit;
class QDateEdit;
class QCheckBox;
class QSpinBox;
class QComboBox;
QT_END_NAMESPACE

/**
 * Full editor for a single Agenda entry (appointment / anniversary / to-do),
 * opened by double-clicking a row. Edits the entry in place on accept: common
 * fields, style (bold/italic/underline + crossed-out), recurrence, alarm, and
 * to-do specifics (priority, due date, list).
 */
class EventEditorDialog : public QDialog
{
    Q_OBJECT

public:
    EventEditorDialog(OrganizerEntry *entry,
                      const QMap<quint8, QString> &todoLists,
                      QWidget *parent = nullptr);

private:
    void buildUi();
    void loadFromEntry();
    void applyToEntry();    // accept handler

    OrganizerEntry *m_entry;
    QMap<quint8, QString> m_todoLists;
    bool m_isTodo{false};
    bool m_isAnniversary{false};

    QLineEdit      *m_summary{nullptr};

    QCheckBox      *m_allDay{nullptr};
    QDateTimeEdit  *m_start{nullptr};
    QDateTimeEdit  *m_end{nullptr};

    QCheckBox      *m_dueEnabled{nullptr};
    QDateEdit      *m_due{nullptr};
    QSpinBox       *m_priority{nullptr};
    QCheckBox      *m_completed{nullptr};
    QComboBox      *m_list{nullptr};

    QCheckBox      *m_bold{nullptr};
    QCheckBox      *m_italic{nullptr};
    QCheckBox      *m_underline{nullptr};
    QCheckBox      *m_crossedOut{nullptr};

    QComboBox      *m_repeatType{nullptr};
    QSpinBox       *m_interval{nullptr};
    QCheckBox      *m_untilEnabled{nullptr};
    QDateEdit      *m_until{nullptr};
    QVector<QCheckBox*> m_weekdays;   // Mon..Sun

    QCheckBox      *m_alarmEnabled{nullptr};
    QSpinBox       *m_alarmMinutes{nullptr};
    QLineEdit      *m_alarmSound{nullptr};

    QPlainTextEdit *m_memo{nullptr};
    QString         m_memoOriginalText;    // decoded memo text as loaded, to detect edits
    bool            m_memoEncrypted{false}; // password-protected: shown read-only, kept as-is
};
