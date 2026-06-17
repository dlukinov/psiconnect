#include <QApplication>
#include <QStyleFactory>
#include "ui/MainWindow.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    app.setApplicationName(QStringLiteral("PsiConnect"));
    app.setApplicationDisplayName(QStringLiteral("PsiConnect"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));
    app.setOrganizationName(QStringLiteral("PsiConnect"));
    app.setOrganizationDomain(QStringLiteral("psiconnect.local"));

    MainWindow window;
    window.show();

    return app.exec();
}
