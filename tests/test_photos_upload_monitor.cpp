#include "photos_upload_monitor.h"

#include <QCoreApplication>
#include <iostream>

namespace {

int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

void expectEq(const QString& actual, const QString& expected,
              const char* message) {
    if (actual != expected) {
        std::cerr << "FAIL: " << message << " (actual='"
                  << actual.toStdString() << "', expected='"
                  << expected.toStdString() << "')\n";
        ++g_failures;
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    // Valid active count
    {
        const auto s = PhotosUploadMonitor::parseQueryOutput(
            0, QStringLiteral("OK:31|100\r\n"), QString());
        expect(s.state == PhotosUploadMonitor::Status::State::Available,
               "OK:31|100 should parse as Available");
        expect(s.remaining == 31 && s.total == 100 && !s.stale,
               "OK:31|100 values mismatch");
        expectEq(s.formatSummary(), QStringLiteral("Photos: 31 / 100 remaining"),
                 "summary format for 31 / 100");
        const QString tip = s.formatTrayTooltip();
        expectEq(tip,
                 QStringLiteral("Custom Android Emulator\nPhotos: 31 / 100 remaining"),
                 "tooltip format for 31 / 100");
        expect(tip.size() <= 127, "tooltip fits Windows 127-char limit");
    }

    // Done (0 / N)
    {
        const auto s = PhotosUploadMonitor::parseQueryOutput(
            0, QStringLiteral("OK:0|100\n"), QString());
        expect(s.state == PhotosUploadMonitor::Status::State::Available,
               "OK:0|100 should parse as Available");
        expectEq(s.formatSummary(),
                 QStringLiteral("Photos: 0 / 100 remaining (done)"),
                 "done summary format");
    }

    // Empty library (0 / 0)
    {
        const auto s = PhotosUploadMonitor::parseQueryOutput(
            0, QStringLiteral("OK:0|0\n"), QString());
        expect(s.state == PhotosUploadMonitor::Status::State::Available,
               "OK:0|0 should parse as Available");
        expectEq(s.formatSummary(), QStringLiteral("Photos: 0 / 0 remaining"),
                 "empty library summary format");
    }

    // Reject impossible count (remaining > total)
    {
        const auto s = PhotosUploadMonitor::parseQueryOutput(
            0, QStringLiteral("OK:12|10\n"), QString());
        expect(s.state == PhotosUploadMonitor::Status::State::Unavailable,
               "remaining > total must be rejected");
        expectEq(s.detail, QStringLiteral("bad count"), "bad count detail");
    }

    // Transient ADB offline / not found errors
    {
        const auto offline = PhotosUploadMonitor::parseQueryOutput(
            1, QString(), QStringLiteral("adb.exe: device offline\r\n"));
        expect(offline.state == PhotosUploadMonitor::Status::State::WaitingForAdb,
               "device offline should map to WaitingForAdb");

        const auto notFound = PhotosUploadMonitor::parseQueryOutput(
            1, QString(),
            QStringLiteral("adb.exe: device '192.168.137.10:5555' not found\r\n"));
        expect(notFound.state == PhotosUploadMonitor::Status::State::WaitingForAdb,
               "device not found should map to WaitingForAdb");

        auto stale = notFound;
        stale.remaining = 31;
        stale.total = 100;
        stale.stale = true;
        expectEq(stale.formatSummary(),
                 QStringLiteral("Photos: 31 / 100 remaining (offline)"),
                 "stale offline summary format");
    }

    // Guest-reported diagnostic errors
    {
        const auto notRoot = PhotosUploadMonitor::parseQueryOutput(
            0, QStringLiteral("ERR:NOT_ROOT\n"), QString());
        expect(notRoot.state == PhotosUploadMonitor::Status::State::Unavailable,
               "ERR:NOT_ROOT should be Unavailable");
        expectEq(notRoot.detail, QStringLiteral("root ADB required"),
                 "ERR:NOT_ROOT detail");

        const auto queryFailed = PhotosUploadMonitor::parseQueryOutput(
            0, QStringLiteral("ERR:QUERY_FAILED\n"), QString());
        expect(queryFailed.state == PhotosUploadMonitor::Status::State::Unavailable,
               "ERR:QUERY_FAILED should be Unavailable");
        expectEq(queryFailed.detail, QStringLiteral("query failed"),
                 "ERR:QUERY_FAILED detail");
    }

    // Tooltip truncation guard for Windows NOTIFYICONDATA.szTip
    {
        PhotosUploadMonitor::Status longStatus;
        longStatus.state = PhotosUploadMonitor::Status::State::Unavailable;
        longStatus.detail = QString(200, QLatin1Char('x'));
        const QString tip = longStatus.formatTrayTooltip();
        expect(tip.size() == 127, "overlong tooltip truncated to 127 chars");
        expect(tip.endsWith(QStringLiteral("...")), "truncated tooltip ends with ...");
    }

    // Guest script uses read-only URI, LF endings, dynamic account id, and active remote filter
    {
        const QByteArray script = PhotosUploadMonitor::buildGuestQueryScript();
        expect(!script.contains('\r'), "guest script must use LF line endings");
        expect(script.contains("mode=ro"), "guest script must open DB read-only");
        expect(script.contains("backup_prefs_account_id"),
               "guest script must discover active account dynamically");
        expect(script.contains("r.state = 0"),
               "guest script must check active (non-trashed) remote_media");
        expect(script.contains("l.trash_timestamp IS NULL"),
               "guest script must exclude locally trashed items");
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed.\n";
        return 1;
    }
    std::cout << "All PhotosUploadMonitor tests passed.\n";
    return 0;
}
