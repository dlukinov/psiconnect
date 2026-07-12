#include "SisMetadata.h"

#include "sisfile.h"      // pulls in sisfileheader.h + sistypes.h

#include <QFile>

SisMetadata readSisMetadata(const QString &sisFilePath)
{
    SisMetadata m;

    QFile f(sisFilePath);
    if (!f.open(QIODevice::ReadOnly)) return m;
    QByteArray data = f.readAll();
    f.close();
    if (data.isEmpty()) return m;

    // fillFrom() validates a header CRC against a static table that must be built
    // first; without it every parse fails ("bad crc").
    createCRCTable();
    SISFile sis;
    if (sis.fillFrom(reinterpret_cast<uint8_t *>(data.data()), data.size()) != SIS_OK)
        return m;

    m.valid = true;
    m.name  = QString::fromLatin1(reinterpret_cast<const char *>(sis.getName()));
    m.major = sis.m_header.m_major;
    m.minor = sis.m_header.m_minor;
    m.uid   = sis.m_header.m_uid1;
    return m;
}
