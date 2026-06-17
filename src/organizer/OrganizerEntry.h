#pragma once

#include <QObject>
#include <QString>
#include <QDateTime>
#include <QVariantMap>

/**
 * Base class for all organizer entry types.
 * Supports contact, appointment, to-do, and memo entries found
 * on both SIBO and EPOC Psion devices.
 */
class OrganizerEntry
{
public:
    enum class Type {
        Unknown,
        Contact,
        Appointment,
        Anniversary,
        Todo,
        Memo
    };

    OrganizerEntry() = default;
    virtual ~OrganizerEntry() = default;

    Type type() const { return m_type; }
    QString uid() const { return m_uid; }

    QString summary() const;
    void setSummary(const QString &s);

    QString description() const;
    void setDescription(const QString &d);

    QDateTime startDateTime() const;
    void setStartDateTime(const QDateTime &dt);

    QDateTime endDateTime() const;
    void setEndDateTime(const QDateTime &dt);

    // Generic field storage for type-specific fields
    QVariantMap fields() const { return m_fields; }
    QVariant field(const QString &key) const { return m_fields.value(key); }
    void setField(const QString &key, const QVariant &value) { m_fields[key] = value; }

    static QString typeToString(Type t);
    static Type typeFromString(const QString &s);

protected:
    Type        m_type{Type::Unknown};
    QString     m_uid;
    QString     m_summary;
    QString     m_description;
    QDateTime   m_startDateTime;
    QDateTime   m_endDateTime;
    QVariantMap m_fields;
};

class ContactEntry : public OrganizerEntry
{
public:
    ContactEntry();
    QString firstName() const;
    QString lastName() const;
    QString phone() const;
    QString email() const;
    void setFirstName(const QString &v);
    void setLastName(const QString &v);
    void setPhone(const QString &v);
    void setEmail(const QString &v);
};

class AppointmentEntry : public OrganizerEntry
{
public:
    AppointmentEntry();
    bool isAllDay() const;
    void setAllDay(bool allDay);
    QString location() const;
    void setLocation(const QString &loc);
};

class AnniversaryEntry : public OrganizerEntry
{
public:
    AnniversaryEntry();
    int baseYear() const;
    void setBaseYear(int year);
};

class TodoEntry : public OrganizerEntry
{
public:
    TodoEntry();
    bool isCompleted() const;
    void setCompleted(bool done);
    int priority() const;
    void setPriority(int p);
};
