#pragma once

#include <QObject>
#include <QList>
#include <memory>

class PdaProfile;

/**
 * Manages the collection of PDA profiles stored on disk.
 *
 * Profiles are persisted as JSON files under:
 *   QStandardPaths::AppDataLocation / "profiles" / <uid>.json
 */
class ProfileManager : public QObject
{
    Q_OBJECT

public:
    explicit ProfileManager(QObject *parent = nullptr);

    /** Load all profiles from disk. Call once at startup. */
    void load();

    /** Persist all profiles to disk. */
    void save() const;

    /** All loaded profiles. */
    QList<PdaProfile*> profiles() const;

    /** Look up a profile by UID.  Returns nullptr if not found. */
    PdaProfile* findByUid(const QString &uid) const;

    /** Look up a profile by serial number.  Returns nullptr if not found. */
    PdaProfile* findBySerial(const QString &serial) const;

    /**
     * Create a new profile and add it to the collection.
     * The manager takes ownership of the returned profile.
     */
    PdaProfile* createProfile(const QString &name);

    /** Remove the profile with the given UID and delete it from disk. */
    void removeProfile(const QString &uid);

    /** Return the filesystem path used for a profile's vault (created if absent). */
    QString vaultPathForUid(const QString &uid) const;

signals:
    void profileAdded(PdaProfile *profile);
    void profileRemoved(const QString &uid);

private:
    QString profilesDir() const;
    QString profileFilePath(const QString &uid) const;

    QList<PdaProfile*> m_profiles;
};
