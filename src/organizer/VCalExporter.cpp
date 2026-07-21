#include "VCalExporter.h"
#include "OrganizerEntry.h"

#include <QCoreApplication>
#include <QFile>
#include <QTextStream>
#include <QDateTime>

VCalExporter::VCalExporter(QObject *parent)
    : QObject(parent)
{}

QString VCalExporter::errorString() const { return m_errorString; }

// ── iCalendar import ──────────────────────────────────────────────────────────
namespace {

// Unescape an iCalendar TEXT value (RFC 5545): \\n \\, \\; \\\\.
QString icsUnescape(const QString &v)
{
    QString out;
    out.reserve(v.size());
    for (int i = 0; i < v.size(); ++i) {
        if (v.at(i) == QLatin1Char('\\') && i + 1 < v.size()) {
            const QChar n = v.at(++i);
            if (n == QLatin1Char('n') || n == QLatin1Char('N')) out.append(QLatin1Char('\n'));
            else out.append(n);
        } else {
            out.append(v.at(i));
        }
    }
    return out;
}

// Parse an iCalendar date/date-time value (e.g. 20260619T090000, ...Z, 20260619).
QDateTime icsParseDateTime(const QString &value, bool *dateOnly)
{
    QString v = value.trimmed();
    const bool utc = v.endsWith(QLatin1Char('Z'));
    if (utc) v.chop(1);
    if (v.contains(QLatin1Char('T'))) {
        if (dateOnly) *dateOnly = false;
        QDateTime dt = QDateTime::fromString(v, QStringLiteral("yyyyMMddTHHmmss"));
        if (utc) { dt.setTimeSpec(Qt::UTC); dt = dt.toLocalTime(); }
        return dt;
    }
    if (dateOnly) *dateOnly = true;
    return QDateTime(QDate::fromString(v, QStringLiteral("yyyyMMdd")), QTime(0, 0));
}

} // namespace

QList<OrganizerEntry*> VCalExporter::importFromIcs(const QString &filePath,
                                                   const QByteArray &sourceCodec)
{
    m_errorString.clear();
    QList<OrganizerEntry*> out;

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        m_errorString = tr("Cannot read %1: %2").arg(filePath, f.errorString());
        return out;
    }
    QTextStream in(&f);
    in.setCodec(sourceCodec.isEmpty() ? QByteArrayLiteral("UTF-8").constData()
                                      : sourceCodec.constData());

    // Unfold continuation lines (a leading space/tab continues the previous line).
    QStringList lines;
    while (!in.atEnd()) {
        QString line = in.readLine();
        if (!line.isEmpty() && (line.at(0) == QLatin1Char(' ') || line.at(0) == QLatin1Char('\t'))
            && !lines.isEmpty())
            lines.last() += line.mid(1);
        else
            lines << line;
    }

    enum Block { None, Event, Todo } block = None;
    QString summary, description, location, status, dtStart, dtEnd, due;
    int priority = 0;
    bool startDateOnly = false;
    auto reset = [&]() {
        summary.clear(); description.clear(); location.clear(); status.clear();
        dtStart.clear(); dtEnd.clear(); due.clear(); priority = 0; startDateOnly = false;
    };

    for (const QString &raw : qAsConst(lines)) {
        const QString line = raw.trimmed();
        if (line.compare(QLatin1String("BEGIN:VEVENT"), Qt::CaseInsensitive) == 0) {
            block = Event; reset(); continue;
        }
        if (line.compare(QLatin1String("BEGIN:VTODO"), Qt::CaseInsensitive) == 0) {
            block = Todo; reset(); continue;
        }
        if (line.compare(QLatin1String("END:VEVENT"), Qt::CaseInsensitive) == 0) {
            if (block == Event && !summary.isEmpty()) {
                const QDateTime start = icsParseDateTime(dtStart, &startDateOnly);
                auto *appt = new AppointmentEntry();
                appt->setSummary(summary);
                appt->setDescription(description);
                if (!location.isEmpty()) appt->setLocation(location);
                if (start.isValid()) appt->setStartDateTime(start);
                bool endDateOnly = false;
                const QDateTime end = dtEnd.isEmpty() ? QDateTime()
                                                      : icsParseDateTime(dtEnd, &endDateOnly);
                if (end.isValid()) appt->setEndDateTime(end);
                else if (start.isValid()) appt->setEndDateTime(start.addSecs(3600));
                appt->setAllDay(startDateOnly);
                out << appt;
            }
            block = None; continue;
        }
        if (line.compare(QLatin1String("END:VTODO"), Qt::CaseInsensitive) == 0) {
            if (block == Todo && !summary.isEmpty()) {
                auto *todo = new TodoEntry();
                todo->setSummary(summary);
                todo->setDescription(description);
                bool d = false;
                const QDateTime dueDt = due.isEmpty() ? QDateTime() : icsParseDateTime(due, &d);
                if (dueDt.isValid()) todo->setStartDateTime(dueDt);
                todo->setPriority(priority > 0 ? qBound(1, priority, 9) : 5);
                todo->setCompleted(status.compare(QLatin1String("COMPLETED"), Qt::CaseInsensitive) == 0);
                out << todo;
            }
            block = None; continue;
        }
        if (block == None) continue;

        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon < 0) continue;
        QString name = line.left(colon);
        const QString params = name.contains(QLatin1Char(';'))
                                   ? name.section(QLatin1Char(';'), 1) : QString();
        name = name.section(QLatin1Char(';'), 0, 0).toUpper();
        const QString value = icsUnescape(line.mid(colon + 1));

        if (name == QLatin1String("SUMMARY"))          summary = value;
        else if (name == QLatin1String("DESCRIPTION")) description = value;
        else if (name == QLatin1String("LOCATION"))    location = value;
        else if (name == QLatin1String("STATUS"))      status = value;
        else if (name == QLatin1String("PRIORITY"))    priority = value.toInt();
        else if (name == QLatin1String("DTSTART")) {
            dtStart = value;
            if (params.contains(QLatin1String("DATE"), Qt::CaseInsensitive)
                && !params.contains(QLatin1String("DATE-TIME"), Qt::CaseInsensitive))
                startDateOnly = true;
        }
        else if (name == QLatin1String("DTEND"))       dtEnd = value;
        else if (name == QLatin1String("DUE"))         due = value;
    }
    return out;
}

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
    out << QStringLiteral("PRODID:-//PsiConnect//PsiConnect %1//EN\r\n")
               .arg(QCoreApplication::applicationVersion());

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
