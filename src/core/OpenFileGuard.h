#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

class QWidget;
class PlpConnection;

struct OpenFileConflict {
    QString filePath;
    QString processName;
    /**
     * Whether processName is a real, running process we can pass to
     * stopProgram(). When false the device still reports the file as locked, but
     * we could only name the owner for display — the user has to close it on the
     * device. (Common on EPOC, where fuser names the document, not a process.)
     */
    bool stoppable{false};
};

class OpenFileGuard
{
public:
    /**
     * @param progress called before each file with its index; return false to
     *        stop early. Every file costs a round trip to the device.
     */
    static QList<OpenFileConflict> findOpenFiles(PlpConnection *connection,
                                                 const QStringList &remoteFiles,
                                                 const std::function<bool(int)> &progress = {});

    /**
     * Make sure none of @p remoteFiles is open on the device before an operation.
     *
     * Closes what it can (stopProgram) and, for locks it can't clear itself, makes
     * the user close them and retry — the operation is gated on the files actually
     * being free.
     *
     * @param skippedFiles when non-null, the user is additionally offered "skip
     *        these files": the still-locked paths are appended here and the call
     *        returns true so the caller can proceed *without* them. Pass nullptr
     *        for operations where skipping makes no sense.
     * @return true to proceed, false if the user cancelled.
     */
    static bool promptAndClose(QWidget *parent,
                               PlpConnection *connection,
                               const QString &operationName,
                               const QStringList &remoteFiles,
                               QString *errorMessage = nullptr,
                               QStringList *skippedFiles = nullptr);

    /**
     * Make sure no program on a SIBO device has files open on @p drive, which a
     * format needs: the device refuses to format a drive in use ("locked").
     *
     * Asks the device itself which programs are using the drive (NCP_QUERY_DRIVE),
     * offers to close the ordinary apps among them, and otherwise lets the user
     * close them on the device and retry. System processes are listed but never
     * stopped. If the device can't say, returns true and leaves it to the format.
     *
     * @return true to proceed, false if the user cancelled.
     */
    static bool promptCloseDriveUsers(QWidget *parent,
                                      PlpConnection *connection,
                                      const QString &operationName,
                                      char drive);
};
