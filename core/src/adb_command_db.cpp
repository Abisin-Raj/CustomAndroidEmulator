#include "core/adb_command_db.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>
#include <QVariant>

namespace core {

namespace {

QList<AdbCommandEntry> builtinSeedCommands() {
    return {
        {0, QStringLiteral("Boot Status"), QStringLiteral("System & Boot"),
         QStringLiteral("getprop sys.boot_completed"),
         QStringLiteral("Check whether Android userspace finished booting (1 = complete)."), true, true, 0},
        {0, QStringLiteral("Force Healthy Battery (Low SystemUI CPU)"), QStringLiteral("Battery & Power"),
         QStringLiteral("dumpsys battery set ac 1 && dumpsys battery set present 1 && dumpsys battery set level 100 && dumpsys battery set status 5"),
         QStringLiteral("Prevents SystemUI NotificationShadeWindowView measure loops in virtualized environments."), true, true, 0},
        {0, QStringLiteral("Reset Battery Simulation"), QStringLiteral("Battery & Power"),
         QStringLiteral("dumpsys battery reset"),
         QStringLiteral("Restore normal battery reporting."), true, false, 0},
        {0, QStringLiteral("Current Focused Window"), QStringLiteral("Display & SurfaceFlinger"),
         QStringLiteral("dumpsys window windows | grep -E 'mCurrentFocus|mFocusedApp'"),
         QStringLiteral("Inspect the currently focused Android activity/window."), true, true, 0},
        {0, QStringLiteral("SurfaceFlinger Latency / FPS"), QStringLiteral("Display & SurfaceFlinger"),
         QStringLiteral("dumpsys SurfaceFlinger --latency"),
         QStringLiteral("Dump SurfaceFlinger frame timestamps."), true, false, 0},
        {0, QStringLiteral("Set Resolution & Density"), QStringLiteral("Display & SurfaceFlinger"),
         QStringLiteral("wm size {width}x{height} && wm density {density}"),
         QStringLiteral("Override virtual display geometry and DPI."), true, false, 0},
        {0, QStringLiteral("Reset Resolution & Density"), QStringLiteral("Display & SurfaceFlinger"),
         QStringLiteral("wm size reset && wm density reset"),
         QStringLiteral("Restore default display size and DPI."), true, false, 0},
        {0, QStringLiteral("Disable Animations (Fast UI)"), QStringLiteral("Display & SurfaceFlinger"),
         QStringLiteral("settings put global window_animation_scale 0 && settings put global transition_animation_scale 0 && settings put global animator_duration_scale 0"),
         QStringLiteral("Disable window/transition/animator scales for faster UI response."), true, false, 0},
        {0, QStringLiteral("List Installed Packages"), QStringLiteral("Packages & AOT"),
         QStringLiteral("pm list packages -3"),
         QStringLiteral("List installed third-party Android packages."), true, false, 0},
        {0, QStringLiteral("Force Stop Package"), QStringLiteral("Packages & AOT"),
         QStringLiteral("am force-stop {package}"),
         QStringLiteral("Force-stop an application package."), true, true, 0},
        {0, QStringLiteral("Clear App Data"), QStringLiteral("Packages & AOT"),
         QStringLiteral("pm clear {package}"),
         QStringLiteral("Clear all runtime data and cache for a package."), true, false, 0},
        {0, QStringLiteral("AOT Speed Compile Package"), QStringLiteral("Packages & AOT"),
         QStringLiteral("cmd package compile -m speed -f {package}"),
         QStringLiteral("Ahead-of-time compile a package for faster execution under TCG."), true, false, 0},
        {0, QStringLiteral("Launch Activity / App"), QStringLiteral("Packages & AOT"),
         QStringLiteral("monkey -p {package} -c android.intent.category.LAUNCHER 1"),
         QStringLiteral("Launch the main launcher activity for a package."), true, false, 0},
        {0, QStringLiteral("Recent Crash Logcat"), QStringLiteral("Logs & Tombstones"),
         QStringLiteral("logcat -b crash -d -v time"),
         QStringLiteral("Dump the Android crash logcat buffer."), true, true, 0},
        {0, QStringLiteral("List Native Tombstones"), QStringLiteral("Logs & Tombstones"),
         QStringLiteral("ls -lh /data/tombstones"),
         QStringLiteral("Check native crash tombstone files."), true, false, 0},
        {0, QStringLiteral("Kernel dmesg Errors"), QStringLiteral("Logs & Tombstones"),
         QStringLiteral("dmesg -l err,crit,alert,emerg | tail -n 80"),
         QStringLiteral("Inspect recent kernel error messages."), true, false, 0},
        {0, QStringLiteral("Memory & ION / DMA Summary"), QStringLiteral("System & Boot"),
         QStringLiteral("cat /proc/meminfo | head -n 15 && dumpsys meminfo --short"),
         QStringLiteral("Inspect guest memory usage and top memory consumers."), true, false, 0},
        {0, QStringLiteral("Storage Disk Usage"), QStringLiteral("Network & Storage"),
         QStringLiteral("df -h /system /vendor /data /sdcard"),
         QStringLiteral("Show filesystem mount sizes and free space."), true, false, 0},
        {0, QStringLiteral("Network Interfaces & Routes"), QStringLiteral("Network & Storage"),
         QStringLiteral("ip addr show && ip route show"),
         QStringLiteral("Inspect guest network interfaces and routing."), true, false, 0}
    };
}

} // namespace

AdbCommandDb::AdbCommandDb(const QString& dbPath)
    : m_dbPath(dbPath.trimmed().isEmpty() ? defaultDatabasePath() : QDir::cleanPath(dbPath)),
      m_connName(QStringLiteral("adb_cmd_db_") + QUuid::createUuid().toString(QUuid::WithoutBraces)) {
}

QString AdbCommandDb::defaultDatabasePath() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) {
        dir = QDir::currentPath();
    }
    return QDir(dir).filePath(QStringLiteral("adb_commands.db"));
}

QString AdbCommandDb::connectionName() const {
    return m_connName;
}

bool AdbCommandDb::initialize(QString* errorOut) {
    QFileInfo fi(m_dbPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create database directory: %1").arg(fi.absolutePath());
        return false;
    }

    QSqlDatabase db = QSqlDatabase::contains(m_connName)
        ? QSqlDatabase::database(m_connName)
        : QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connName);
    db.setDatabaseName(m_dbPath);
    if (!db.open()) {
        if (errorOut) *errorOut = db.lastError().text();
        return false;
    }

    QSqlQuery q(db);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS adb_commands ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "name TEXT NOT NULL,"
            "category TEXT NOT NULL,"
            "command_template TEXT NOT NULL UNIQUE,"
            "description TEXT NOT NULL DEFAULT '',"
            "is_builtin INTEGER NOT NULL DEFAULT 0,"
            "pinned INTEGER NOT NULL DEFAULT 0,"
            "run_count INTEGER NOT NULL DEFAULT 0)"))) {
        if (errorOut) *errorOut = q.lastError().text();
        return false;
    }

    return seedBuiltinsIfEmpty(errorOut);
}

bool AdbCommandDb::seedBuiltinsIfEmpty(QString* errorOut) {
    QSqlDatabase db = QSqlDatabase::database(m_connName);
    QSqlQuery countQ(db);
    if (!countQ.exec(QStringLiteral("SELECT COUNT(*) FROM adb_commands"))) {
        if (errorOut) *errorOut = countQ.lastError().text();
        return false;
    }
    if (countQ.next() && countQ.value(0).toInt() > 0) {
        return true;
    }

    for (const AdbCommandEntry& seed : builtinSeedCommands()) {
        QSqlQuery ins(db);
        ins.prepare(QStringLiteral(
            "INSERT OR IGNORE INTO adb_commands "
            "(name, category, command_template, description, is_builtin, pinned, run_count) "
            "VALUES (?, ?, ?, ?, ?, ?, ?)"));
        ins.addBindValue(seed.name);
        ins.addBindValue(seed.category);
        ins.addBindValue(seed.commandTemplate);
        ins.addBindValue(seed.description);
        ins.addBindValue(seed.isBuiltin ? 1 : 0);
        ins.addBindValue(seed.pinned ? 1 : 0);
        ins.addBindValue(seed.runCount);
        if (!ins.exec()) {
            if (errorOut) *errorOut = ins.lastError().text();
            return false;
        }
    }
    return true;
}

QList<AdbCommandEntry> AdbCommandDb::allCommands() const {
    return search(QString(), QString());
}

QList<AdbCommandEntry> AdbCommandDb::search(const QString& query,
                                            const QString& category) const {
    QList<AdbCommandEntry> results;
    QSqlDatabase db = QSqlDatabase::database(m_connName);
    if (!db.isOpen()) {
        return results;
    }

    QString sql = QStringLiteral(
        "SELECT id, name, category, command_template, description, is_builtin, pinned, run_count "
        "FROM adb_commands WHERE 1=1");
    if (!category.trimmed().isEmpty() && category != QStringLiteral("All")) {
        sql += QStringLiteral(" AND category = :cat");
    }
    if (!query.trimmed().isEmpty()) {
        sql += QStringLiteral(
            " AND (name LIKE :q OR command_template LIKE :q OR description LIKE :q OR category LIKE :q)");
    }
    sql += QStringLiteral(" ORDER BY pinned DESC, run_count DESC, category ASC, name ASC");

    QSqlQuery q(db);
    q.prepare(sql);
    if (!category.trimmed().isEmpty() && category != QStringLiteral("All")) {
        q.bindValue(QStringLiteral(":cat"), category);
    }
    if (!query.trimmed().isEmpty()) {
        q.bindValue(QStringLiteral(":q"), QStringLiteral("%") + query.trimmed() + QStringLiteral("%"));
    }

    if (!q.exec()) {
        return results;
    }
    while (q.next()) {
        AdbCommandEntry e;
        e.id = q.value(0).toInt();
        e.name = q.value(1).toString();
        e.category = q.value(2).toString();
        e.commandTemplate = q.value(3).toString();
        e.description = q.value(4).toString();
        e.isBuiltin = q.value(5).toInt() != 0;
        e.pinned = q.value(6).toInt() != 0;
        e.runCount = q.value(7).toInt();
        results.append(e);
    }
    return results;
}

QStringList AdbCommandDb::categories() const {
    QStringList cats;
    QSqlDatabase db = QSqlDatabase::database(m_connName);
    if (!db.isOpen()) return cats;
    QSqlQuery q(db);
    if (q.exec(QStringLiteral("SELECT DISTINCT category FROM adb_commands ORDER BY category ASC"))) {
        while (q.next()) {
            cats.append(q.value(0).toString());
        }
    }
    return cats;
}

bool AdbCommandDb::upsertCommand(AdbCommandEntry& entry, QString* errorOut) {
    QSqlDatabase db = QSqlDatabase::database(m_connName);
    if (!db.isOpen()) {
        if (errorOut) *errorOut = QStringLiteral("Database is not open.");
        return false;
    }
    QSqlQuery q(db);
    auto nonNull = [](const QString& s) {
        const QString t = s.trimmed();
        return t.isEmpty() ? QStringLiteral("") : t;
    };
    const QString safeName = nonNull(entry.name);
    const QString safeCat = nonNull(entry.category).isEmpty() ? QStringLiteral("Custom") : nonNull(entry.category);
    const QString safeCmd = nonNull(entry.commandTemplate);
    const QString safeDesc = nonNull(entry.description);
    if (entry.id > 0) {
        q.prepare(QStringLiteral(
            "UPDATE adb_commands SET name=?, category=?, command_template=?, description=?, pinned=? WHERE id=?"));
        q.addBindValue(safeName);
        q.addBindValue(safeCat);
        q.addBindValue(safeCmd);
        q.addBindValue(safeDesc);
        q.addBindValue(entry.pinned ? 1 : 0);
        q.addBindValue(entry.id);
    } else {
        q.prepare(QStringLiteral(
            "INSERT INTO adb_commands (name, category, command_template, description, is_builtin, pinned, run_count) "
            "VALUES (?, ?, ?, ?, ?, ?, ?)"));
        q.addBindValue(safeName);
        q.addBindValue(safeCat);
        q.addBindValue(safeCmd);
        q.addBindValue(safeDesc);
        q.addBindValue(entry.isBuiltin ? 1 : 0);
        q.addBindValue(entry.pinned ? 1 : 0);
        q.addBindValue(entry.runCount);
    }
    if (!q.exec()) {
        if (errorOut) *errorOut = q.lastError().text();
        return false;
    }
    if (entry.id <= 0) {
        entry.id = q.lastInsertId().toInt();
    }
    return true;
}

bool AdbCommandDb::removeCommand(int id, QString* errorOut) {
    QSqlDatabase db = QSqlDatabase::database(m_connName);
    if (!db.isOpen()) return false;
    QSqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM adb_commands WHERE id = ? AND is_builtin = 0"));
    q.addBindValue(id);
    if (!q.exec()) {
        if (errorOut) *errorOut = q.lastError().text();
        return false;
    }
    return q.numRowsAffected() > 0;
}

bool AdbCommandDb::recordUsage(int id) {
    QSqlDatabase db = QSqlDatabase::database(m_connName);
    if (!db.isOpen() || id <= 0) return false;
    QSqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE adb_commands SET run_count = run_count + 1 WHERE id = ?"));
    q.addBindValue(id);
    return q.exec();
}

QStringList AdbCommandDb::extractPlaceholders(const QString& commandTemplate) {
    QStringList names;
    QSet<QString> seen;
    static const QRegularExpression re(QStringLiteral("\\{([A-Za-z0-9_]+)\\}"));
    auto it = re.globalMatch(commandTemplate);
    while (it.hasNext()) {
        const QString name = it.next().captured(1);
        if (!seen.contains(name)) {
            seen.insert(name);
            names.append(name);
        }
    }
    return names;
}

QString AdbCommandDb::substitutePlaceholders(const QString& commandTemplate,
                                             const QHash<QString, QString>& values) {
    QString result = commandTemplate;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        result.replace(QStringLiteral("{") + it.key() + QStringLiteral("}"), it.value());
    }
    return result;
}

} // namespace core
