#include <QApplication>
#include <QByteArray>
#include <QIcon>
#include <QSocketNotifier>
#include <QStyleFactory>
#include <QProcessEnvironment>
#include <cstdio>
#include "ui/MainWindow.h"
#include "core/LogBridge.h"

#ifdef Q_OS_UNIX
#include <sys/socket.h>
#include <signal.h>
#include <unistd.h>

// Socket pair used to bridge Unix signals into the Qt event loop.
static int g_sigFd[2];

static void unixSignalHandler(int)
{
    char byte = 1;
    // write() is async-signal-safe
    ::write(g_sigFd[0], &byte, sizeof(byte));
}

static void installUnixSignalHandlers()
{
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, g_sigFd) != 0) {
        qFatal("socketpair() failed");
    }

    struct sigaction sa;
    sa.sa_handler = unixSignalHandler;
    ::sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGINT,  &sa, nullptr);
    ::sigaction(SIGHUP,  &sa, nullptr);
}
#endif

int main(int argc, char *argv[])
{
#ifdef Q_OS_UNIX
    // Some environments expose Wayland variables even when the Qt Wayland
    // platform plugin is unavailable. Prefer xcb unless explicitly set.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", QByteArray("xcb"));
    }
#endif

    QApplication app(argc, argv);

    LogBridge::instance()->install();
        std::fprintf(stderr, "PsiConnect startup: log bridge active\n");

    app.setApplicationName(QStringLiteral("PsiConnect"));
    app.setApplicationDisplayName(QStringLiteral("PsiConnect"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));
    app.setOrganizationName(QStringLiteral("PsiConnect"));
    app.setOrganizationDomain(QStringLiteral("psiconnect.local"));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/psiconnect.svg")));

#ifdef Q_OS_UNIX
    installUnixSignalHandlers();

    // When the notifier fires we drain the byte and ask Qt to quit cleanly,
    // which triggers aboutToQuit → disconnectDevice() → ncpd termination.
    auto *sigNotifier = new QSocketNotifier(g_sigFd[1], QSocketNotifier::Read, &app);
    QObject::connect(sigNotifier, &QSocketNotifier::activated, &app, [&]() {
        sigNotifier->setEnabled(false);
        char byte;
        ::read(g_sigFd[1], &byte, sizeof(byte));
        sigNotifier->setEnabled(true);
        app.quit();
    });
#endif

    MainWindow window;

    // Ensure ncpd is always stopped on clean exit (window close, app.quit(), etc.)
    QObject::connect(&app, &QCoreApplication::aboutToQuit,
                     &window, [&window]() {
        window.forceDisconnect();
    });

    window.show();

    return app.exec();
}
