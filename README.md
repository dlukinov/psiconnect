# PsiConnect

Qt 5 GUI frontend for the [plptools](https://github.com/rrthomas/plptools) Psion PDA connectivity library.

PsiConnect replaces the old PsiWin application and provides a modern Linux GUI for synchronising data between a PC and a Psion PDA.

## Features

| Feature | Status |
|---------|--------|
| PDA profile management (create / edit / view) | ✅ |
| Organizer sync — contacts, appointments, to-dos | ✅ |
| Export to iCalendar (.ics) and vCard (.vcf) | ✅ |
| File Manager (browse, get, put, delete) | ✅ |
| Application install (.sis / .app) | ✅ |
| Local application library / store | ✅ |
| SIBO (Series 3) support | ✅ |
| EPOC (Series 5 / Revo / netBook) support | ✅ |
| Auto-detect Psion on serial port | ✅ |

## Supported Devices

### SIBO (Series 3 OS)
- Psion Series 3, 3a, 3c, 3mx
- Psion Siena
- Psion Workabout

### EPOC (Symbian OS predecessor)
- Psion Series 5, 5mx
- Psion Series 7
- Psion Revo, Revo Plus
- Psion netBook
- Psion Mako

## Architecture

```
PsiConnect
├── core/               Backend logic (no Qt Widgets dependency)
│   ├── PdaProfile      Profile data model + JSON persistence
│   ├── ProfileManager  CRUD for profiles stored in AppData
│   ├── PlpConnection   Thin C++ wrapper around plptools RFSV/RPCS API
│   ├── ConnectionManager   Manages ncpd daemon lifetime + retry logic
│   ├── DeviceDetector  Serial port hot-plug detection
│   └── AppLibrary      Local .sis/.app catalog
├── organizer/          Organizer data handling
│   ├── OrganizerEntry  Common entry base (Contact, Appointment, Todo)
│   ├── SiboParser      SIBO binary .DBF parser
│   ├── EpocParser      EPOC binary CDB/Agenda parser
│   ├── OrganizerModel  QAbstractTableModel for QTableView
│   └── VCalExporter    iCalendar 2.0 + vCard 3.0 exporter
└── ui/                 Qt Widgets UI
    ├── MainWindow      Main window with sidebar navigation
    ├── ProfileDialog   Create/edit PDA profile dialog
    ├── DashboardWidget Profile list + connection status
    ├── FileManagerWidget   Psion file browser
    ├── OrganizerWidget     Organizer view/sync/export
    ├── AppManagerWidget    Install/remove apps on PDA
    └── AppStoreWidget      Local app library catalog
```

## How it Works

```
Psion PDA ──serial──► ncpd daemon ──TCP (127.0.0.1:7501)──► PsiConnect
```

- **ncpd** (part of plptools) runs as a process and speaks the NCP protocol over the serial link.
- PsiConnect starts ncpd automatically when connecting a profile, then communicates with it via TCP using the RFSV (remote file system) and RPCS (remote process/system) protocol factories from libplp.

## Requirements

### Runtime
- `plptools` package (provides `ncpd`, `sisinstall`, `libplp.so`)
- Qt 5 runtime libraries

### Build
```
sudo apt install \
    plptools \
    qtbase5-dev \
    libqt5serialport5-dev \
    libqt5svg5-dev \
    libqt5charts5-dev \
    qttools5-dev \
    qttools5-dev-tools \
    cmake \
    ninja-build \
    g++
```

## Building

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Run directly:
```bash
./build/src/psiconnect
```

Install system-wide:
```bash
sudo cmake --install build
```

## Connecting your Psion

1. Create a PDA profile (File → New PDA Profile).
2. Set the serial port your Psion is connected to (e.g. `/dev/ttyUSB0`).
3. Click **Connect** on the Dashboard.
4. PsiConnect will start `ncpd` automatically and establish the connection.

For USB-serial adapters the port is typically `/dev/ttyUSB0`.  
For built-in RS-232 ports it is `/dev/ttyS0`.

You may need to add your user to the `dialout` group:
```bash
sudo usermod -aG dialout $USER
# then log out and back in
```

## License

GPL v2 (same as plptools).
