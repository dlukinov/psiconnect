#pragma once

#include <QString>

/** Metadata read from an EPOC .sis package header. */
struct SisMetadata {
    bool    valid = false;   ///< false if the file is not a parseable .sis
    QString name;            ///< component name in the selected language
    int     major = 0;       ///< package version, major
    int     minor = 0;       ///< package version, minor
    quint32 uid   = 0;       ///< application UID (uid1)
};

/**
 * Parse a local .sis file for catalog metadata (no device needed).
 * Returns { valid = false } if the file is missing or not a valid .sis.
 */
SisMetadata readSisMetadata(const QString &sisFilePath);
