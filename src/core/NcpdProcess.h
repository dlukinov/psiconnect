#pragma once

#include <QProcess>

/**
 * QProcess subclass that sets PR_SET_PDEATHSIG on the child process so
 * that ncpd receives SIGTERM if PsiConnect is killed (even with SIGKILL).
 */
class NcpdProcess : public QProcess
{
    Q_OBJECT
public:
    explicit NcpdProcess(QObject *parent = nullptr) : QProcess(parent) {}

protected:
#ifdef Q_OS_UNIX
    void setupChildProcess() override;
#endif
};
