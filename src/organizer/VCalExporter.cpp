#include "VCalExporter.h"
#include "OrganizerEntry.h"

#include <QFile>
#include <QTextStream>
#include <QDateTime>

VCalExporter::VCalExporter(QObject *parent)
    : QObject(parent)
{}

QString VCalExporter::errorString() const { return m_errorString; }

// ── iCalendar export ──────────────────────────────────────────────────────────

bool VCalExporter::exportToIcs(const QList<OrganizerEntry*> &entries,
                                const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_errorString = tr("Cannot write %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QTextStream out(&f);
    out.setCodec("UTF-8");
    out << "BEGIN:VCALENDAR\r\n";
    out << "VERSION:2.0\r\n";
    out << "PRODID:-//PsiConnect//PsiConnect 0.1//EN\r\n";

    for (const auto *entry : entries) {
        if (!entry) continue;
        switch (entry->type()) {
        case OrganizerEntry::Type::Appointment:
        case OrganizerEntry::Type::Anniversary:
            out << entryToVEvent(entry);
            break;
        case OrganizerEntry::Type::Todo:
            out << entryToVTodo(entry);
            break;
        default:
            break;
        }
    }

    out << "END:VCALENDAR\r\n";
    return true;
}

bool VCalExporter::exportToVcf(const QList<OrganizerEntry*> &entries,
                                const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_errorString = tr("Cannot write %1: %2").arg(filePath, f.errorString());
        return false;
    }

    QTextStream out(&f);
    out.setCodec("UTF-8");

    for (const auto *entry : entries) {
        if (!entry || entry->type() != OrganizerEntry::Type::Contact) continue;
        out << entryToVCard(entry);
    }

    return true;
}

QString VCalExporter::entryToVEvent(const OrganizerEntry *e) const
{
    QString s;
    s += QStringLiteral("BEGIN:VEVENT\r\n");
    s += QStringLiteral("UID:") + e->uid() + QStringLiteral("\r\n");
    if (e->startDateTime().isValid())
        s += QStringLiteral("DTSTART:") + icsDateTime(e->startDateTime()) + QStringLiteral("\r\n");
    if (e->endDateTime().isValid())
        s += QStringLiteral("DTEND:") + icsDateTime(e->endDateTime()) + QStringLiteral("\r\n");
    if (!e->summary().isEmpty())
        s += foldLine(QStringLiteral("SUMMARY:") + e->summary()) + QStringLiteral("\r\n");
    if (!e->description().isEmpty())
        s += foldLine(QStringLiteral("DESCRIPTION:") + e->description()) + QStringLiteral("\r\n");
    if (e->type() == OrganizerEntry::Type::Appointment) {
        const auto *appt = static_cast<const AppointmentEntry*>(e);
        if (!appt->location().isEmpty())
            s += foldLine(QStringLiteral("LOCATION:") + appt->location()) + QStringLiteral("\r\n");
    }
    s += QStringLiteral("END:VEVENT\r\n");
    return s;
}

QString VCalExporter::entryToVTodo(const OrganizerEntry *e) const
{
    const auto *todo = static_cast<const TodoEntry*>(e);
    QString s;
    s += QStringLiteral("BEGIN:VTODO\r\n");
    s += QStringLiteral("UID:") + e->uid() + QStringLiteral("\r\n");
    if (!e->summary().isEmpty())
        s += foldLine(QStringLiteral("SUMMARY:") + e->summary()) + QStringLiteral("\r\n");
    s += QStringLiteral("PRIORITY:") + QString::number(todo->priority()) + QStringLiteral("\r\n");
    s += QStringLiteral("STATUS:") + (todo->isCompleted()
         ? QStringLiteral("COMPLETED") : QStringLiteral("NEEDS-ACTION")) + QStringLiteral("\r\n");
    s += QStringLiteral("END:VTODO\r\n");
    return s;
}

QString VCalExporter::entryToVCard(const OrganizerEntry *e) const
{
    const auto *c = static_cast<const ContactEntry*>(e);
    QString s;
    s += QStringLiteral("BEGIN:VCARD\r\n");
    s += QStringLiteral("VERSION:3.0\r\n");
    s += QStringLiteral("N:") + c->lastName() + QLatin1Char(';')
       + c->firstName() + QStringLiteral(";;;\r\n");
    s += QStringLiteral("FN:") + c->firstName() + QLatin1Char(' ')
       + c->lastName() + QStringLiteral("\r\n");
    if (!c->phone().isEmpty())
        s += QStringLiteral("TEL:") + c->phone() + QStringLiteral("\r\n");
    if (!c->email().isEmpty())
        s += QStringLiteral("EMAIL:") + c->email() + QStringLiteral("\r\n");
    s += QStringLiteral("END:VCARD\r\n");
    return s;
}

// ── Helpers ───────────────────────────────────────────────────────────────────

QString VCalExporter::foldLine(const QString &line)
{
    // RFC 5545 §3.1: fold lines longer than 75 octets
    if (line.length() <= 75) return line;
    QString result;
    int pos = 0;
    while (pos < line.length()) {
        if (pos > 0) result += QStringLiteral("\r\n ");
        result += line.mid(pos, 75);
        pos += 75;
    }
    return result;
}

QString VCalExporter::icsDateTime(const QDateTime &dt)
{
    return dt.toUTC().toString(QStringLiteral("yyyyMMddTHHmmssZ"));
}
