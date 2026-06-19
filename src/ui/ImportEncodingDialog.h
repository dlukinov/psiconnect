#pragma once

#include <QByteArray>
#include <QDialog>

QT_BEGIN_NAMESPACE
class QComboBox;
QT_END_NAMESPACE

/**
 * Asks, before importing a vCard/iCalendar file, for:
 *  - the source file's text encoding (default Unicode/UTF-8, the standard), and
 *  - the target device code page the text will be stored in on the Psion
 *    (8-bit; default the profile's current page).
 */
class ImportEncodingDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ImportEncodingDialog(const QByteArray &currentDevicePage, QWidget *parent = nullptr);

    QByteArray sourceCodec() const;   // e.g. "UTF-8" or "Windows-1251"
    QByteArray targetCodec() const;   // device code page

private:
    QComboBox *m_source{nullptr};
    QComboBox *m_target{nullptr};
};
