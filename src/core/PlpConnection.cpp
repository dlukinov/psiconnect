#include "PlpConnection.h"

#include "rfsvfactory.h"
#include "rpcsfactory.h"
#include "rfsv.h"
#include "rpcs.h"
#include "Enum.h"
#include "connectionerror.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QThread>

PlpConnection::PlpConnection(QObject *parent)
    : QObject(parent)
{}

PlpConnection::~PlpConnection()
{
    disconnect();
}

bool PlpConnection::connect(const QString &host, int port)
{
    if (m_connected) disconnect();

    const std::string hostStr = host.toStdString();

    try {
        m_rfsvFactory = std::make_unique<RFSVFactory>(hostStr, port);
        Enum<ConnectionError> rfsvErr;
        m_rfsv = m_rfsvFactory->create(true, &rfsvErr);
        if (!m_rfsv) {
            m_errorString = QString::fromStdString(rfsvErr.toString());
            qWarning() << "PlpConnection: RFSV connect failed:" << m_errorString;
            m_rfsvFactory.reset();
            return false;
        }

        m_rpcsFactory = std::make_unique<RPCSFactory>(hostStr, port);
        Enum<ConnectionError> rpcsErr;
        m_rpcs = m_rpcsFactory->create(true, &rpcsErr);
        if (!m_rpcs) {
            m_errorString = QString::fromStdString(rpcsErr.toString());
            qWarning() << "PlpConnection: RPCS connect failed:" << m_errorString;
            delete m_rfsv;
            m_rfsv = nullptr;
            m_rfsvFactory.reset();
            m_rpcsFactory.reset();
            return false;
        }

        m_connected = true;
        m_errorString.clear();
        emit connected();
        return true;

    } catch (const std::exception &ex) {
        m_errorString = QString::fromLatin1(ex.what());
        qWarning() << "PlpConnection: exception during connect:" << m_errorString;
        return false;
    }
}

void PlpConnection::disconnect()
{
    if (m_rfsv) { delete m_rfsv; m_rfsv = nullptr; }
    if (m_rpcs) { delete m_rpcs; m_rpcs = nullptr; }
    m_rfsvFactory.reset();
    m_rpcsFactory.reset();

    if (m_connected) {
        m_connected = false;
        emit disconnected();
    }
}

bool PlpConnection::isConnected() const { return m_connected; }

RFSV* PlpConnection::rfsvHandle() const { return m_rfsv; }
RPCS* PlpConnection::rpcsHandle() const { return m_rpcs; }

bool PlpConnection::rpcsAvailable() const
{
    if (!m_rpcs) return false;
    // Any real reply (even an error) means the RPCS server answered; only
    // E_PSI_FILE_DISC indicates there is no server behind the handle.
    Enum<RPCS::machs> type;
    return m_rpcs->getMachineType(type) != RFSV::E_PSI_FILE_DISC;
}

bool PlpConnection::ensureRpcsServer()
{
    if (rpcsAvailable()) return true;
    if (!m_rfsv || !m_rpcs) return false;

    // Only upload the server image when it isn't already on the device. M: is a
    // RAM drive, so the image persists across reconnects within a power session;
    // a fresh ncpd session just hasn't registered the server yet, which the
    // reconnect/poll below handles without re-uploading.
    uint32_t attr = 0;
    const Enum<RFSV::errs> statErr = m_rfsv->fgetattr("M:\\SYS$RPCS.IMG", attr);
    const bool alreadyOnDevice = (statErr == RFSV::E_PSI_GEN_NONE);
    qInfo() << "PlpConnection: M:\\SYS$RPCS.IMG present on device?" << alreadyOnDevice
            << "(fgetattr=" << static_cast<int>(statErr) << ")";

    if (!alreadyOnDevice) {
        // Stage the bundled server image to a temp file (copyToPsion needs a path).
        QFile res(QStringLiteral(":/server/SYS$RPCS.IMG"));
        if (!res.open(QIODevice::ReadOnly)) {
            m_errorString = QStringLiteral("RPCS server image is not bundled.");
            qWarning() << "PlpConnection:" << m_errorString;
            return false;
        }
        const QByteArray img = res.readAll();
        res.close();

        // The placeholder shipped in the source tree is tiny; a real SYS$RPCS.IMG
        // is several KB. Refuse to upload a bogus image.
        if (img.size() < 512) {
            m_errorString = QStringLiteral(
                "No RPCS server image is bundled (replace src/resources/server/sysrpcs.img "
                "with the real SYS$RPCS.IMG).");
            qWarning() << "PlpConnection:" << m_errorString;
            return false;
        }

        const QString localImg = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                                     .filePath(QStringLiteral("SYS_RPCS.IMG"));
        QFile out(localImg);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || out.write(img) != img.size()) {
            m_errorString = QStringLiteral("Could not stage the RPCS server image locally.");
            qWarning() << "PlpConnection:" << m_errorString;
            return false;
        }
        out.close();

        qInfo() << "PlpConnection: uploading RPCS server image to M:\\SYS$RPCS.IMG ("
                << img.size() << "bytes)";
        emit rpcsServerProgress(tr("Installing remote command service on device (%1 bytes)…")
                                    .arg(img.size()));
        const QByteArray fromBytes = localImg.toLocal8Bit();
        const Enum<RFSV::errs> up = m_rfsv->copyToPsion(
            fromBytes.constData(), "M:\\SYS$RPCS.IMG", nullptr, nullptr);
        if (up != RFSV::E_PSI_GEN_NONE && up != RFSV::E_PSI_FILE_EXIST) {
            m_errorString = QStringLiteral("Failed to upload RPCS server image (error %1).")
                                .arg(static_cast<int>(up));
            qWarning() << "PlpConnection:" << m_errorString;
            return false;
        }
    }

    // Reconnect RPCS so ncpd re-registers SYS$RPCS; the device's link server then
    // loads the image (freshly uploaded or already present). Loading takes a
    // moment, so poll.
    emit rpcsServerProgress(tr("Starting remote command service…"));
    m_rpcs->reconnect();
    for (int i = 0; i < 12; ++i) {
        if (rpcsAvailable()) {
            qInfo() << "PlpConnection: RPCS server is now available";
            emit rpcsServerProgress(tr("Remote command service ready."));
            m_errorString.clear();
            return true;
        }
        QThread::msleep(300);
    }

    m_errorString = QStringLiteral(
        "The RPCS server is installed but did not come online. The device may need "
        "the Remote Link toggled off and on.");
    qWarning() << "PlpConnection:" << m_errorString;
    return false;
}

QString PlpConnection::errorString() const { return m_errorString; }
