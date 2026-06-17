#include "OrganizerEntry.h"
#include <QUuid>

// ── OrganizerEntry ────────────────────────────────────────────────────────────

QString OrganizerEntry::summary() const { return m_summary; }
void    OrganizerEntry::setSummary(const QString &s) { m_summary = s; }

QString OrganizerEntry::description() const { return m_description; }
void    OrganizerEntry::setDescription(const QString &d) { m_description = d; }

QDateTime OrganizerEntry::startDateTime() const { return m_startDateTime; }
void      OrganizerEntry::setStartDateTime(const QDateTime &dt) { m_startDateTime = dt; }

QDateTime OrganizerEntry::endDateTime() const { return m_endDateTime; }
void      OrganizerEntry::setEndDateTime(const QDateTime &dt) { m_endDateTime = dt; }

QString OrganizerEntry::typeToString(Type t)
{
    switch (t) {
    case Type::Contact:     return QStringLiteral("Contact");
    case Type::Appointment: return QStringLiteral("Appointment");
    case Type::Anniversary: return QStringLiteral("Anniversary");
    case Type::Todo:        return QStringLiteral("Todo");
    case Type::Memo:        return QStringLiteral("Memo");
    default:                return QStringLiteral("Unknown");
    }
}

OrganizerEntry::Type OrganizerEntry::typeFromString(const QString &s)
{
    if (s == QLatin1String("Contact"))     return Type::Contact;
    if (s == QLatin1String("Appointment")) return Type::Appointment;
    if (s == QLatin1String("Anniversary")) return Type::Anniversary;
    if (s == QLatin1String("Todo"))        return Type::Todo;
    if (s == QLatin1String("Memo"))        return Type::Memo;
    return Type::Unknown;
}

// ── ContactEntry ──────────────────────────────────────────────────────────────

ContactEntry::ContactEntry()
{
    m_type = Type::Contact;
    m_uid  = QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString ContactEntry::firstName() const { return m_fields.value(QStringLiteral("firstName")).toString(); }
QString ContactEntry::lastName()  const { return m_fields.value(QStringLiteral("lastName")).toString();  }
QString ContactEntry::phone()     const { return m_fields.value(QStringLiteral("phone")).toString();     }
QString ContactEntry::email()     const { return m_fields.value(QStringLiteral("email")).toString();     }

void ContactEntry::setFirstName(const QString &v) { m_fields[QStringLiteral("firstName")] = v; }
void ContactEntry::setLastName(const QString &v)  { m_fields[QStringLiteral("lastName")]  = v; }
void ContactEntry::setPhone(const QString &v)     { m_fields[QStringLiteral("phone")]     = v; }
void ContactEntry::setEmail(const QString &v)     { m_fields[QStringLiteral("email")]     = v; }

// ── AppointmentEntry ──────────────────────────────────────────────────────────

AppointmentEntry::AppointmentEntry()
{
    m_type = Type::Appointment;
    m_uid  = QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool AppointmentEntry::isAllDay() const
{
    return m_fields.value(QStringLiteral("allDay"), false).toBool();
}
void AppointmentEntry::setAllDay(bool allDay)
{
    m_fields[QStringLiteral("allDay")] = allDay;
}

QString AppointmentEntry::location() const
{
    return m_fields.value(QStringLiteral("location")).toString();
}
void AppointmentEntry::setLocation(const QString &loc)
{
    m_fields[QStringLiteral("location")] = loc;
}

// ── AnniversaryEntry ─────────────────────────────────────────────────────────

AnniversaryEntry::AnniversaryEntry()
{
    m_type = Type::Anniversary;
    m_uid  = QUuid::createUuid().toString(QUuid::WithoutBraces);
}

int AnniversaryEntry::baseYear() const
{
    return m_fields.value(QStringLiteral("baseYear"), 0).toInt();
}

void AnniversaryEntry::setBaseYear(int year)
{
    m_fields[QStringLiteral("baseYear")] = year;
}

// ── TodoEntry ─────────────────────────────────────────────────────────────────

TodoEntry::TodoEntry()
{
    m_type = Type::Todo;
    m_uid  = QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool TodoEntry::isCompleted() const
{
    return m_fields.value(QStringLiteral("completed"), false).toBool();
}
void TodoEntry::setCompleted(bool done)
{
    m_fields[QStringLiteral("completed")] = done;
}

int TodoEntry::priority() const
{
    return m_fields.value(QStringLiteral("priority"), 0).toInt();
}
void TodoEntry::setPriority(int p)
{
    m_fields[QStringLiteral("priority")] = p;
}
