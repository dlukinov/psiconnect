// Runs SsdReclaimer against a simulated Flash SSD, including failures at every
// step after the point where the PC holds the only copy.

#include "SsdReclaimer.h"

#include "bufferstore.h"
#include "drive.h"
#include "plpdirent.h"
#include "tcpsocket.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>
#include <map>

using Err = Enum<RFSV::errs>;
using R = RFSV;

static int g_failures = 0;
#define CHECK(c) do { if (!(c)) { ++g_failures; \
    std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

struct Node { bool dir; QByteArray data; uint32_t time; uint32_t attr; };

class FakeSsd : public RFSV
{
public:
    std::map<QByteArray, Node> nodes;     // "A:\\DIR\\FILE" -> node
    uint32_t capacity = 128 * 1024;
    uint32_t used = 90;
    int writesUntilFailure = -1;          // copyToPsion calls that still succeed
    int formatUntilFailure = -1;
    int formats = 0;
    int copies = 0;
    bool corruptReads = false;
    bool truncateReads = false;
    bool inverseReadOnly = false;         // plptools' and the document's views differ
    bool usable = true;
    MediaType media = MediaType::kFlashDisk;

    FakeSsd() { socket_.reset(new TCPSocket()); }

    void add(const QByteArray &path, const QByteArray &data, uint32_t time, uint32_t attr = 0)
    {
        nodes[path] = { false, data, time, attr };
        used += 31 + data.size();
    }
    void addDir(const QByteArray &path) { nodes[path] = { true, {}, 1000, R::PSI_A_DIR }; used += 26; }

    static PlpDirent dirent(const QByteArray &name, const Node &n)
    {
        PsiTime t;
        t.setSiboTime(n.time);
        t.setUnixTime(t.getTime());
        return PlpDirent(n.data.size(), n.attr, t.getPsiTimeHi(), t.getPsiTimeLo(), "", name.constData());
    }

    Err dir(const char *const pattern, PlpDir &out) override
    {
        out.clear();
        if (!usable) return R::E_PSI_FILE_CORRUPT;
        QByteArray base(pattern);
        base.chop(1);
        for (const auto &kv : nodes) {
            if (!kv.first.startsWith(base)) continue;
            const QByteArray rest = kv.first.mid(base.size());
            if (!rest.contains('\\')) out.push_back(dirent(rest, kv.second));
        }
        return R::E_PSI_GEN_NONE;
    }
    Err fgeteattr(const char *const name, PlpDirent &e) override
    {
        auto it = nodes.find(name);
        if (it == nodes.end()) return R::E_PSI_FILE_NXIST;
        e = dirent(it->first, it->second);
        return R::E_PSI_GEN_NONE;
    }
    Err fsetmtime(const char *const name, const PsiTime t) override
    {
        PsiTime copy(t);
        nodes.at(name).time = copy.getSiboTime();
        used += 17;
        return R::E_PSI_GEN_NONE;
    }
    Err fsetattr(const char *const name, const uint32_t set, const uint32_t unset) override
    {
        uint32_t &a = nodes.at(name).attr;
        a = (a | set) & ~unset;
        if (inverseReadOnly) a ^= R::PSI_A_RDONLY;
        used += 17;
        return R::E_PSI_GEN_NONE;
    }
    Err devinfo(const char d, Drive &out) override
    {
        out = Drive(media, 0, 0, 0, capacity, capacity - used, d, "WORK", 3);
        return usable ? R::E_PSI_GEN_NONE : R::E_PSI_FILE_CORRUPT;
    }
    Err copyFromPsion(const char *from, const char *to, void *ctx, cpCallback_t cb) override
    {
        QByteArray data = nodes.at(from).data;
        if (truncateReads) data.chop(1);
        if (corruptReads && ++copies % 2 == 0 && !data.isEmpty()) data[0] = data[0] ^ 1;
        QFile f(QFile::decodeName(to));
        if (!f.open(QIODevice::WriteOnly)) return R::E_PSI_GEN_FAIL;
        f.write(data);
        return cb(ctx, data.size()) ? R::E_PSI_GEN_NONE : R::E_PSI_FILE_CANCEL;
    }
    Err copyToPsion(const char *const from, const char *const to, void *ctx, cpCallback_t cb) override
    {
        QFile f(QFile::decodeName(from));
        if (!f.open(QIODevice::ReadOnly)) return R::E_PSI_FILE_NXIST;
        QByteArray data = f.readAll();
        const bool fail = writesUntilFailure == 0;
        if (writesUntilFailure > 0) --writesUntilFailure;
        if (fail) data.truncate(data.size() / 2);     // what a dropped link leaves behind
        ++copies;
        nodes[to] = { false, data, 999999999, 0 };
        used += 31 + data.size() + 17 * (data.size() / 666 + 1);
        cb(ctx, data.size());
        return fail ? R::E_PSI_FILE_DISC : R::E_PSI_GEN_NONE;
    }
    Err mkdir(const char *const name) override
    {
        QByteArray p(name);
        if (p.endsWith('\\')) p.chop(1);
        addDir(p);
        return R::E_PSI_GEN_NONE;
    }

    SsdReclaimer::Device device()
    {
        SsdReclaimer::Device d;
        d.fs = this;
        d.formatOpen = [this](char, int &h, int &n) -> Err { h = 7; n = 10; return R::E_PSI_GEN_NONE; };
        // As on a real SIBO: progress is any value >= 0, the end is EOF.
        d.formatRead = [this](int) -> Err {
            if (steps == 10) { steps = 0; return R::E_PSI_FILE_EOF; }
            usable = false;
            nodes.clear();
            if (formatUntilFailure == 0) return R::E_PSI_FILE_DISC;
            if (formatUntilFailure > 0) --formatUntilFailure;
            if (++steps == 10) { usable = true; used = 90; ++formats; }
            // 0, 40, -96 (a byte above 127, read as signed): all progress.
            return static_cast<R::errs>(steps % 3 == 2 ? -96 : steps % 3 * 40);
        };
        return d;
    }
    int steps = 0;

    // Not used by SsdReclaimer.
    Err fopen(const uint32_t, const char *const, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err mktemp(uint32_t &, std::string &) override { return R::E_PSI_GEN_NSUP; }
    Err fcreatefile(const uint32_t, const char *const, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err freplacefile(const uint32_t, const char *const, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err fclose(const uint32_t) override { return R::E_PSI_GEN_NSUP; }
    Err fgetmtime(const char *const, PsiTime &) override { return R::E_PSI_GEN_NSUP; }
    Err fgetattr(const char *const, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err pathtest(const char *const) override { return R::E_PSI_GEN_NSUP; }
    Err dircount(const char *const, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err devlist(uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err fread(const uint32_t, unsigned char *const, const uint32_t, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err fwrite(const uint32_t, const unsigned char *const, const uint32_t, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err copyFromPsion(const char *, int, cpCallback_t) override { return R::E_PSI_GEN_NSUP; }
    Err copyOnPsion(const char *const, const char *const, void *, cpCallback_t) override { return R::E_PSI_GEN_NSUP; }
    Err fsetsize(const uint32_t, const uint32_t) override { return R::E_PSI_GEN_NSUP; }
    Err fseek(const uint32_t, const int32_t, const uint32_t, uint32_t &) override { return R::E_PSI_GEN_NSUP; }
    Err rmdir(const char *const) override { return R::E_PSI_GEN_NSUP; }
    Err rename(const char *const, const char *const) override { return R::E_PSI_GEN_NSUP; }
    Err remove(const char *const) override { return R::E_PSI_GEN_NSUP; }
    Err opendir(const uint32_t, const char *const, RFSVDirHandle &) override { return R::E_PSI_GEN_NSUP; }
    Err readdir(RFSVDirHandle &, PlpDirent &) override { return R::E_PSI_GEN_NSUP; }
    Err closedir(RFSVDirHandle &) override { return R::E_PSI_GEN_NSUP; }
    Err setVolumeName(const char, const char *const) override { return R::E_PSI_GEN_NSUP; }
    uint32_t opMode(const uint32_t) override { return 0; }
    int getProtocolVersion() override { return 3; }
    char defaultInternalDriveLetter() override { return 'M'; }
    std::string deviceConfigurationPath() override { return {}; }
};

static void fill(FakeSsd &ssd)
{
    ssd.addDir("A:\\WRD");
    ssd.addDir("A:\\WRD\\OLD");
    ssd.addDir("A:\\EMPTY");
    ssd.add("A:\\WRD\\NOTES.WRD", QByteArray(5000, 'n'), 800000000);
    ssd.add("A:\\WRD\\OLD\\\xCF\xD0\xC8.WRD", QByteArray(1234, 'c'), 800000100);   // cp1251
    ssd.add("A:\\ZERO.TXT", QByteArray(), 800000200);
    ssd.add("A:\\LOCKED.OPA", QByteArray(300, 'x'), 800000300, R::PSI_A_RDONLY | R::PSI_A_HIDDEN);
    ssd.used += 60000;    // deleted files
}

static bool same(const std::map<QByteArray, Node> &a, const std::map<QByteArray, Node> &b)
{
    if (a.size() != b.size()) return false;
    for (const auto &kv : a) {
        auto it = b.find(kv.first);
        if (it == b.end() || it->second.dir != kv.second.dir || it->second.data != kv.second.data
            || it->second.attr != kv.second.attr
            || (!kv.second.dir && it->second.time != kv.second.time)) return false;
    }
    return true;
}

struct Run {
    QTemporaryDir tmp;
    FakeSsd ssd;
    std::map<QByteArray, Node> original;
    SsdReclaimer::Job job;
    QString error;
    QStringList warnings;

    Run() { fill(ssd); original = ssd.nodes; job.dir = tmp.path() + "/job"; }
    bool prepare(bool twice = false)
    {
        SsdReclaimer e(ssd.device(), "Windows-1251", {});
        return e.scan(job, error) && e.backup(job, twice, error);
    }
    bool rewrite()
    {
        SsdReclaimer e(ssd.device(), "Windows-1251", {});
        return e.formatAndRestore(job, error, warnings);
    }
    // As after restarting the program: everything comes from the PC.
    bool resumeFromDisk()
    {
        const auto jobs = SsdReclaimer::unfinishedJobs(tmp.path());
        if (jobs.size() != 1) return false;
        job = jobs.first();
        SsdReclaimer e(ssd.device(), "Windows-1251", {});
        return e.resume(job, error, warnings);
    }
};

int main()
{
    {   // Everything works; the estimate is honest.
        Run r;
        CHECK(r.prepare(true));
        CHECK(QFile::exists(r.job.dir + QString::fromUtf8("/A/WRD/OLD/ПРИ.WRD")));
        const auto est = SsdReclaimer::estimate(r.job.entries, r.job.capacity, r.job.freeBefore);
        const uint32_t usedBefore = r.ssd.used;
        CHECK(est.fits && est.files == 4 && est.liveBytes == 6534);
        CHECK(r.rewrite());
        CHECK(same(r.original, r.ssd.nodes));
        CHECK(r.warnings.isEmpty());
        CHECK(r.ssd.formats == 1);
        CHECK(qAbs(est.gain - (qint64(usedBefore) - r.ssd.used)) < 200);
        CHECK(SsdReclaimer::unfinishedJobs(r.tmp.path()).isEmpty());
    }
    {   // The device reads the read-only bit the other way round.
        Run r;
        r.ssd.inverseReadOnly = true;
        CHECK(r.prepare() && r.rewrite());
        CHECK(same(r.original, r.ssd.nodes));
    }
    // Backup problems must stop everything before the format.
    for (int kind = 0; kind < 2; ++kind) {
        Run r;
        (kind ? r.ssd.truncateReads : r.ssd.corruptReads) = true;
        CHECK(!r.prepare(true));
        CHECK(same(r.original, r.ssd.nodes));
    }
    {   // SSD changed after the backup.
        Run r;
        CHECK(r.prepare());
        r.ssd.add("A:\\NEW.TXT", "new", 800000400);
        CHECK(!r.rewrite());
        CHECK(r.ssd.formats == 0 && r.ssd.nodes.size() == r.original.size() + 1);
    }
    {   // Backup damaged on the PC.
        Run r;
        CHECK(r.prepare());
        QFile::remove(r.job.dir + "/A/WRD/NOTES.WRD");
        CHECK(!r.rewrite());
        CHECK(same(r.original, r.ssd.nodes));
    }
    {   // The Psion refuses to format.
        Run r;
        CHECK(r.prepare());
        auto dev = r.ssd.device();
        dev.formatOpen = [](char, int &, int &) -> Err { return R::E_PSI_GEN_INUSE; };
        SsdReclaimer e(dev, "Windows-1251", {});
        CHECK(!e.formatAndRestore(r.job, r.error, r.warnings));
        CHECK(same(r.original, r.ssd.nodes));
        CHECK(SsdReclaimer::unfinishedJobs(r.tmp.path()).isEmpty());
    }
    {   // The Psion accepts the format, then turns down the first step: drive locked.
        Run r;
        CHECK(r.prepare());
        auto dev = r.ssd.device();
        dev.formatRead = [](int) -> Err { return R::E_PSI_FILE_LOCKED; };
        SsdReclaimer e(dev, "Windows-1251", {});
        CHECK(!e.formatAndRestore(r.job, r.error, r.warnings));
        CHECK(same(r.original, r.ssd.nodes));
        CHECK(r.error.contains("Nothing was erased"));
        CHECK(r.job.phase == SsdReclaimer::Phase::BackedUp);
        CHECK(SsdReclaimer::unfinishedJobs(r.tmp.path()).isEmpty());
    }
    {   // Step 1 fails with a SIBO code plptools has no name for: battery too low.
        Run r;
        CHECK(r.prepare());
        auto dev = r.ssd.device();
        dev.formatRead = [](int) -> Err { return static_cast<R::errs>(-25); };
        SsdReclaimer e(dev, "Windows-1251", {});
        CHECK(!e.formatAndRestore(r.job, r.error, r.warnings));
        CHECK(r.error.contains("-25") && r.error.contains("batteries"));
        CHECK(!r.error.contains("OUT-OF-RANGE"));
        CHECK(r.error.contains("Nothing was erased"));
        CHECK(SsdReclaimer::unfinishedJobs(r.tmp.path()).isEmpty());
    }
    {   // Left "formatting" by an earlier attempt that erased nothing; still locked.
        Run r;
        CHECK(r.prepare());
        r.job.phase = SsdReclaimer::Phase::Formatting;
        CHECK(SsdReclaimer::saveJob(r.job));
        const auto jobs = SsdReclaimer::unfinishedJobs(r.tmp.path());
        CHECK(jobs.size() == 1);
        r.job = jobs.value(0);
        auto dev = r.ssd.device();
        dev.formatOpen = [](char, int &, int &) -> Err { return R::E_PSI_FILE_LOCKED; };
        SsdReclaimer e(dev, "Windows-1251", {});
        CHECK(!e.resume(r.job, r.error, r.warnings));
        CHECK(same(r.original, r.ssd.nodes));
        CHECK(r.error.contains("Nothing was erased"));
        CHECK(SsdReclaimer::unfinishedJobs(r.tmp.path()).isEmpty());
    }
    for (int step = 0; step < 10; ++step) {   // Format dies at each step.
        Run r;
        CHECK(r.prepare());
        r.ssd.formatUntilFailure = step;
        CHECK(!r.rewrite());
        r.ssd.formatUntilFailure = -1;
        r.ssd.steps = 0;
        CHECK(r.resumeFromDisk());
        CHECK(same(r.original, r.ssd.nodes));
    }
    for (int file = 0; file < 4; ++file) {    // Restore dies at each file.
        Run r;
        CHECK(r.prepare());
        r.ssd.writesUntilFailure = file;
        CHECK(!r.rewrite());
        r.ssd.writesUntilFailure = -1;
        r.ssd.copies = 0;
        CHECK(r.resumeFromDisk());
        CHECK(same(r.original, r.ssd.nodes));
        CHECK(r.ssd.formats == 1);
        CHECK(r.ssd.copies == 4 - file);      // finished files aren't rewritten
    }
    for (int failing = 0; failing < 2; ++failing) {   // Another SSD inserted before resuming.
        Run r;
        CHECK(r.prepare());
        (failing ? r.ssd.formatUntilFailure : r.ssd.writesUntilFailure) = 1;
        CHECK(!r.rewrite());
        const int formats = r.ssd.formats;
        r.ssd.formatUntilFailure = r.ssd.writesUntilFailure = -1;
        r.ssd.usable = true;
        r.ssd.capacity *= 2;
        r.ssd.nodes.clear();
        r.ssd.add("A:\\OTHER.TXT", "precious", 800000500);
        const auto other = r.ssd.nodes;
        CHECK(!r.resumeFromDisk());
        CHECK(same(other, r.ssd.nodes) && r.ssd.formats == formats);
    }
    {   // Not a Flash SSD.
        Run r;
        r.ssd.media = MediaType::kRAM;
        CHECK(!r.prepare());
    }
    {   // Full of live files: must not claim they fit back.
        DeviceEntry e;
        e.remote = "A:\\BIG"; e.local = "A/BIG"; e.size = 127000;
        CHECK(!SsdReclaimer::estimate({ e }, 128 * 1024, 0).fits);
    }
    {   // The open-file check before a backup covers subfolders, minus exclusions.
        Run r;
        const QString old = QString::fromLatin1("A:\\WRD\\OLD\\\xCF\xD0\xC8.WRD");
        auto list = [&](const QStringList &ex) {
            QStringList l = DeviceManifest::filesToBackUp(&r.ssd, { "a" }, ex, "Windows-1251");
            l.sort();
            return l;
        };
        CHECK(list({}) == QStringList({ "A:\\LOCKED.OPA", "A:\\WRD\\NOTES.WRD", old, "A:\\ZERO.TXT" }));
        CHECK(list({ "wrd" }) == QStringList({ "A:\\LOCKED.OPA", "A:\\ZERO.TXT" }));
        CHECK(list({ "WRD/OLD", "*.TXT" }) == QStringList({ "A:\\LOCKED.OPA", "A:\\WRD\\NOTES.WRD" }));
        r.ssd.media = MediaType::kROM;
        CHECK(list({}).isEmpty());
    }
    // Names survive the round trip, whatever the bytes are.
    for (const char *cp : { "", "Windows-1251", "IBM850" })
        for (int b = 1; b < 256; ++b) {
            const QByteArray raw = QByteArray("A") + char(b) + "41";
            const QString local = DeviceManifest::localName(raw, cp);
            CHECK(!local.contains('/') && DeviceManifest::deviceName(local, cp) == raw);
        }

    std::printf(g_failures ? "%d failure(s)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
