#include "VCardMapper.h"
#include "OrganizerEntry.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QTextStream>

namespace {

// vCard value escaping (RFC 6350): backslash, comma, semicolon and newlines.
QString vcfEscape(const QString &v)
{
    QString out = v;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char(';'), QStringLiteral("\\;"));
    out.replace(QLatin1Char(','), QStringLiteral("\\,"));
    out.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    return out;
}

QString vcfUnescape(const QString &v)
{
    QString out;
    out.reserve(v.size());
    for (int i = 0; i < v.size(); ++i) {
        if (v.at(i) == QLatin1Char('\\') && i + 1 < v.size()) {
            const QChar n = v.at(++i);
            if (n == QLatin1Char('n') || n == QLatin1Char('N')) out.append(QLatin1Char('\n'));
            else out.append(n);   // \\  \;  \,
        } else {
            out.append(v.at(i));
        }
    }
    return out;
}

// Does a label look like it holds the given concept? (case-insensitive substring)
bool labelHas(const QString &label, std::initializer_list<const char*> needles)
{
    const QString l = label.toLower();
    for (const char *n : needles)
        if (l.contains(QLatin1String(n))) return true;
    return false;
}

} // namespace

QString VCardMapper::fieldLabel(Field f)
{
    switch (f) {
    case FullName:  return QObject::tr("Full name");
    case LastName:  return QObject::tr("Last name");
    case FirstName: return QObject::tr("First name");
    case Phone:     return QObject::tr("Phone");
    case Email:     return QObject::tr("Email");
    case Company:   return QObject::tr("Company");
    case Address:   return QObject::tr("Address");
    case Notes:     return QObject::tr("Notes");
    default:        return QString();
    }
}

VCardMapper::Mapping VCardMapper::autoMap(const QStringList &labels)
{
    Mapping m;
    for (int i = 0; i < labels.size(); ++i) {
        const QString &l = labels.at(i);
        if (l.isEmpty()) continue;
        if (!m.contains(LastName) && labelHas(l, {"last", "surname"}))           m[LastName] = i;
        else if (!m.contains(FirstName) && labelHas(l, {"first", "fore"}))       m[FirstName] = i;
        if (!m.contains(Phone) && labelHas(l, {"tel", "phone", "mobile", "fax", "work", "home"}))
            m[Phone] = i;
        if (!m.contains(Email) && labelHas(l, {"mail"}))                         m[Email] = i;
        if (!m.contains(Company) && labelHas(l, {"company", "org", "business"})) m[Company] = i;
        if (!m.contains(Address) && labelHas(l, {"address", "addr"}))            m[Address] = i;
        if (!m.contains(Notes) && labelHas(l, {"note", "memo", "comment"}))      m[Notes] = i;
        // A bare "name" column (not last/first/company) is the full name.
        if (!m.contains(FullName) && labelHas(l, {"name"})
            && !labelHas(l, {"last", "first", "sur", "fore", "company", "user", "file"}))
            m[FullName] = i;
    }
    return m;
}

QString VCardMapper::serialize(const Mapping &m)
{
    QJsonObject o;
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
        o.insert(QString::number(it.key()), it.value());
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

VCardMapper::Mapping VCardMapper::deserialize(const QString &json)
{
    Mapping m;
    const QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    for (auto it = o.constBegin(); it != o.constEnd(); ++it)
        m.insert(it.key().toInt(), it.value().toInt());
    return m;
}

bool VCardMapper::exportVcf(const QList<OrganizerEntry*> &contacts, const Mapping &map,
                            const QString &filePath, QString *error)
{
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QObject::tr("Cannot write %1: %2").arg(filePath, f.errorString());
        return false;
    }
    QTextStream out(&f);
    out.setCodec("UTF-8");

    for (const OrganizerEntry *e : contacts) {
        if (!e || e->type() != OrganizerEntry::Type::Contact) continue;
        const QVariantList vals = e->field(QStringLiteral("siboDataValues")).toList();
        auto col = [&](Field fld) -> QString {
            const int c = map.value(fld, -1);
            return (c >= 0 && c < vals.size()) ? vals.at(c).toString() : QString();
        };

        const QString full = col(FullName);
        const QString last = col(LastName);
        const QString first = col(FirstName);
        QString family = last, given = first, fn;
        if (!last.isEmpty() || !first.isEmpty())
            fn = QStringLiteral("%1 %2").arg(first, last).trimmed();
        if (fn.isEmpty()) { fn = full; family = full; given.clear(); }

        out << "BEGIN:VCARD\r\n" << "VERSION:3.0\r\n";
        out << "N:" << vcfEscape(family) << ';' << vcfEscape(given) << ";;;\r\n";
        out << "FN:" << vcfEscape(fn) << "\r\n";
        const QString phone = col(Phone), email = col(Email),
                      company = col(Company), address = col(Address), note = col(Notes);
        if (!phone.isEmpty())   out << "TEL:" << vcfEscape(phone) << "\r\n";
        if (!email.isEmpty())   out << "EMAIL:" << vcfEscape(email) << "\r\n";
        if (!company.isEmpty()) out << "ORG:" << vcfEscape(company) << "\r\n";
        if (!address.isEmpty()) out << "ADR:;;" << vcfEscape(address) << ";;;;\r\n";
        if (!note.isEmpty())    out << "NOTE:" << vcfEscape(note) << "\r\n";
        out << "END:VCARD\r\n";
    }
    return true;
}

QList<OrganizerEntry*> VCardMapper::importVcf(const QString &filePath, const Mapping &map,
                                              int columnCount, QString *error,
                                              const QByteArray &sourceCodec)
{
    QList<OrganizerEntry*> out;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error) *error = QObject::tr("Cannot read %1: %2").arg(filePath, f.errorString());
        return out;
    }
    QTextStream in(&f);
    in.setCodec(sourceCodec.isEmpty() ? QByteArrayLiteral("UTF-8").constData()
                                      : sourceCodec.constData());

    // Unfold folded lines (a leading space/tab continues the previous line).
    QStringList lines;
    while (!in.atEnd()) {
        QString line = in.readLine();
        if (!line.isEmpty() && (line.at(0) == QLatin1Char(' ') || line.at(0) == QLatin1Char('\t'))
            && !lines.isEmpty())
            lines.last() += line.mid(1);
        else
            lines << line;
    }

    auto setCol = [columnCount](QVariantList &vals, const Mapping &m, Field fld, const QString &v) {
        const int c = m.value(fld, -1);
        if (c >= 0 && c < columnCount && !v.isEmpty()) vals[c] = v;
    };

    bool inCard = false;
    QVariantList vals;
    QString family, given, full, phone, email, company, address, note;
    auto reset = [&]() {
        vals = QVariantList();
        for (int i = 0; i < columnCount; ++i) vals.append(QString());
        family.clear(); given.clear(); full.clear();
        phone.clear(); email.clear(); company.clear(); address.clear(); note.clear();
    };

    for (const QString &raw : qAsConst(lines)) {
        const QString line = raw.trimmed();
        if (line.compare(QLatin1String("BEGIN:VCARD"), Qt::CaseInsensitive) == 0) {
            inCard = true; reset(); continue;
        }
        if (line.compare(QLatin1String("END:VCARD"), Qt::CaseInsensitive) == 0) {
            if (inCard) {
                if (full.isEmpty()) full = QStringLiteral("%1 %2").arg(given, family).trimmed();
                setCol(vals, map, FullName, full);
                setCol(vals, map, LastName, family);
                setCol(vals, map, FirstName, given);
                setCol(vals, map, Phone, phone);
                setCol(vals, map, Email, email);
                setCol(vals, map, Company, company);
                setCol(vals, map, Address, address);
                setCol(vals, map, Notes, note);

                auto *c = new ContactEntry();
                c->setField(QStringLiteral("siboDataValues"), vals);
                // Role fields (for identity/merge + the fixed-column fallback).
                c->setLastName(family.isEmpty() ? full : family);
                c->setFirstName(given);
                c->setPhone(phone);
                c->setEmail(email);
                c->setSummary(full.isEmpty() ? c->lastName() : full);
                out << c;
            }
            inCard = false; continue;
        }
        if (!inCard) continue;

        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon < 0) continue;
        QString name = line.left(colon);
        const QString value = vcfUnescape(line.mid(colon + 1));
        const int semi = name.indexOf(QLatin1Char(';'));   // strip property parameters
        if (semi >= 0) name = name.left(semi);
        name = name.toUpper();

        if (name == QLatin1String("N")) {
            const QStringList p = value.split(QLatin1Char(';'));
            family = p.value(0);
            given = p.value(1);
        } else if (name == QLatin1String("FN")) {
            full = value;
        } else if (name == QLatin1String("TEL") && phone.isEmpty()) {
            phone = value;
        } else if (name == QLatin1String("EMAIL") && email.isEmpty()) {
            email = value;
        } else if (name == QLatin1String("ORG") && company.isEmpty()) {
            company = value.split(QLatin1Char(';')).value(0);   // ORG: company;unit
        } else if (name == QLatin1String("ADR") && address.isEmpty()) {
            QStringList parts;
            for (const QString &c : value.split(QLatin1Char(';')))
                if (!c.trimmed().isEmpty()) parts << c.trimmed();
            address = parts.join(QStringLiteral(", "));
        } else if (name == QLatin1String("NOTE") && note.isEmpty()) {
            note = value;
        }
    }
    return out;
}
