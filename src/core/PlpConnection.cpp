#include "PlpConnection.h"

#include "rfsvfactory.h"
#include "rpcsfactory.h"
#include "rfsv.h"
#include "rpcs.h"
#include "Enum.h"
#include "connectionerror.h"

#include <QDebug>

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

QString PlpConnection::errorString() const { return m_errorString; }
