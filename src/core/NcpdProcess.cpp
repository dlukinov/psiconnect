#include "NcpdProcess.h"

#ifdef Q_OS_UNIX
#include <sys/prctl.h>
#include <signal.h>

void NcpdProcess::setupChildProcess()
{
    // Called in the child process after fork(), before exec().
    // If the parent (PsiConnect) dies for any reason — including SIGKILL —
    // the kernel will send SIGTERM to this child (ncpd).
    ::prctl(PR_SET_PDEATHSIG, SIGTERM);
}
#endif
