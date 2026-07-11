/*
 * This file is part of plptools.
 *
 *  Copyright (C) 2002 Daniel Brahneborg <basic@chello.se>
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  along with this program; if not, see <https://www.gnu.org/licenses/>.
 *
 */
#pragma once

#include "sistypes.h"

#include <sys/types.h>

class Psion;
class SISFile;
class SISFileLink;
class SISFileRecord;

/**
 * A minimal SIS installer.
 * Handles recursive sis files.
 */
class SISInstaller
{
public:

    SISInstaller();

    virtual ~SISInstaller();

    SisRC run(SISFile* file, uint8_t* buf, off_t len);

    SisRC run(SISFile* file, uint8_t* buf, off_t len, SISFile* parent);

    /**
     * Ask the user which drive to install to.
     */
    void selectDrive();

    /**
     * PsiConnect: pre-select the installation drive so selectDrive() uses it
     * instead of prompting on stdin (there is no console in the GUI).
     */
    void setDrive(char drive)
        {
        m_preselectedDrive = drive;
        }

    /**
     * PsiConnect: return the already-installed component that shares this
     * package's application UID (uid1), or nullptr if none. EPOC identifies
     * applications by UID, so this is the authoritative "already installed"
     * test. Loads the installed list on first use; run() reuses it afterwards.
     */
    SISFile* findInstalled(SISFile* file);

    /**
     * PsiConnect: remove the files an installed package recorded in its residual
     * .sis (EPOC-style uninstall). setPsion() must be called first. Does not
     * delete the residual .sis itself — the caller does that.
     */
    void uninstall(SISFile* sisFile);

    /**
     * Set the base pointer to the list of already installed
     * applications, so we don't have to scan it for every sis
     * component.
     */
    void setInstalled(SISFileLink* installed)
        {
        m_installed = installed;
        }

    /**
     * Set the Psion manager.
     */
    void setPsion(Psion* psion);

private:

    char m_drive;

    char m_preselectedDrive;   // PsiConnect: chosen in the GUI, 0 = ask

    int m_fileNo;

    Psion* m_psion;

    uint8_t* m_buf;

    SISFile* m_file;

    SISFileLink* m_installed;

    int m_lastSisFile;

    bool m_ownInstalled;

    enum {
        FILE_OK,
        FILE_SKIP,
        FILE_ABORT,
    };

    /**
     * Store the contents of a buffer in a file on the Psion.
     */
    void copyBuf(const uint8_t* buf, int len, char* name);

    /**
     * Copy a file to the Psion.
     */
    void copyFile(SISFileRecord* fileRecord);

    void createDirs(char* filename);

    int installFile(SISFileRecord* fileRecord);

    SisRC loadInstalled();

    void loadPsionSis(const char* name);

    void removeFile(SISFileRecord* fileRecord);

    void uninstallFile(SISFileRecord* fileRecord);

};
