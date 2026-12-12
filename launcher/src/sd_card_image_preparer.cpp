#include "sd_card_image_preparer.h"
#include "core/logger.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <io.h>
#endif

namespace {

constexpr quint64 kSectorBytes = 512;
constexpr quint64 kPartitionStart = 2048;
constexpr quint64 kClusterBytes = 64 * kSectorBytes;
constexpr quint64 kHeadroomBytes = 512ULL * 1024 * 1024;
constexpr quint64 kFatOverheadBytes = 32ULL * 1024 * 1024;
constexpr quint64 kMinFat32CardBytes = 512ULL * 1024 * 1024;
constexpr quint64 kSmallClusterThresholdBytes = 4ULL * 1024 * 1024 * 1024;
constexpr quint64 kVerifyReserveBytes = 16ULL * 1024 * 1024;
constexpr int kCopyBatchSize = 40;
constexpr quint64 kFat32MaxFileBytes = 0xffffffffULL;

quint64 computeCardBytes(quint64 allocatedBytes) {
  const quint64 target = allocatedBytes + kHeadroomBytes +
                         kPartitionStart * kSectorBytes + kFatOverheadBytes;
  const quint64 clamped = qMax(kMinFat32CardBytes, target);
  quint64 pow2 = kMinFat32CardBytes;
  while (pow2 < clamped && pow2 <= (std::numeric_limits<quint64>::max() >> 1)) {
    pow2 <<= 1;
  }
  return pow2;
}

quint8 sectorsPerClusterForCard(quint64 cardBytes) {
  return cardBytes < kSmallClusterThresholdBytes ? 8 : 64;
}

bool markSparse(QFile &file, QString *error) {
#ifdef Q_OS_WIN
  const intptr_t osHandle = _get_osfhandle(file.handle());
  if (osHandle == -1 ||
      !DeviceIoControl(reinterpret_cast<HANDLE>(osHandle), FSCTL_SET_SPARSE,
                       nullptr, 0, nullptr, 0, nullptr, nullptr)) {
    *error = QString("Could not mark the SD image sparse (Win32 error %1).")
                 .arg(GetLastError());
    return false;
  }
  return true;
#else
  Q_UNUSED(file);
  *error = "Sparse SD image creation is currently supported only on Windows.";
  return false;
#endif
}

struct Entry {
  QString absolutePath;
  QString relativePath;
  bool directory = false;
  quint64 size = 0;
  QByteArray sha256;
};

struct SourceManifest {
  std::vector<Entry> entries;
  QByteArray sha256;
  quint64 fileBytes = 0;
  quint64 largestFileBytes = 0;
  quint64 estimatedAllocatedBytes = 0;
  quint64 rootDirectorySlots = 1; // volume-label entry
};

QString toFatPath(QString path) {
  path = QDir::fromNativeSeparators(path);
  while (path.startsWith('/')) path.remove(0, 1);
  return path;
}

bool hashFile(const QString &path, QByteArray *digest, quint64 *size,
              QString *error, const std::atomic<bool> *cancel = nullptr,
              const std::function<void(quint64)> &onProgress = {}) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    *error = QString("Cannot read '%1': %2").arg(path, file.errorString());
    return false;
  }

  QCryptographicHash hash(QCryptographicHash::Sha256);
  quint64 total = 0;
  QByteArray buffer(1024 * 1024, Qt::Uninitialized);
  while (!file.atEnd()) {
    if (cancel && cancel->load()) {
      *error = "SD image preparation was cancelled.";
      return false;
    }
    const qint64 got = file.read(buffer.data(), buffer.size());
    if (got < 0) {
      *error = QString("Read failed for '%1': %2").arg(path, file.errorString());
      return false;
    }
    if (got == 0) break;
    hash.addData(buffer.constData(), got);
    total += static_cast<quint64>(got);
    if (onProgress) onProgress(total);
  }
  *digest = hash.result();
  *size = total;
  return true;
}

bool isGeneratedSdCacheArtifact(const QString &name) {
  static const QRegularExpression cardImage(
      QStringLiteral(R"(^sdcard(?:32)?_[0-9a-f]{64}(?:_[0-9a-f]{64})?\.raw$)"),
      QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression manifest(
      QStringLiteral(R"(^manifest_[0-9a-f]{64}\.json$)"),
      QRegularExpression::CaseInsensitiveOption);
  return cardImage.match(name).hasMatch() || manifest.match(name).hasMatch();
}

quint64 roundUp(quint64 value, quint64 unit) {
  return value == 0 ? 0 : ((value + unit - 1) / unit) * unit;
}

int longNameSlots(const QString &name) {
  // One short-name entry plus the VFAT UTF-16 long-name entries.
  return 1 + (name.size() + 12) / 13;
}

bool isValidFatName(const QString &name, QString *reason) {
  if (name.isEmpty() || name == "." || name == "..") {
    *reason = "empty or reserved path component";
    return false;
  }
  if (name.endsWith('.') || name.endsWith(' ')) {
    *reason = "FAT does not preserve trailing dots or spaces";
    return false;
  }
  if (name.size() > 255) {
    *reason = "FAT long filenames are limited to 255 UTF-16 code units";
    return false;
  }
  for (QChar ch : name) {
    if (ch.unicode() < 0x20 || QStringLiteral("<>:\"/\\|?*").contains(ch)) {
      *reason = "contains a character that FAT/Windows cannot represent";
      return false;
    }
  }

  QString base = name.section('.', 0, 0).toUpper();
  static const QSet<QString> reserved = {
      "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4",
      "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3",
      "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
  if (reserved.contains(base)) {
    *reason = "uses a reserved Windows device name";
    return false;
  }
  return true;
}

bool hashSourceTree(const QString &rootPath, SourceManifest *manifest,
                    const std::atomic<bool> &cancel, QString *error,
                    const std::function<void(const QString &, int)> &progress,
                    int progressStart, int progressEnd) {
  const QFileInfo rootInfo(rootPath);
  if (!rootInfo.exists() || !rootInfo.isDir() || rootInfo.isSymLink()) {
    *error = "Choose an existing Windows directory that is not a symbolic link.";
    return false;
  }

  const QDir root(rootPath);
  std::vector<Entry> entries;
  QDirIterator it(rootPath,
                  QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden |
                      QDir::System,
                  QDirIterator::Subdirectories);
  std::map<QString, std::set<QString>> siblingNames;
  quint64 fileBytes = 0;
  quint64 allocated = 0;
  quint64 rootSlots = 1;

  while (it.hasNext()) {
    if (cancel.load()) {
      *error = "SD image preparation was cancelled.";
      return false;
    }
    const QString absolute = QDir::cleanPath(it.next());
    const QFileInfo info(absolute);
    if (info.isSymLink() || (info.isFile() && !info.isReadable())) {
      *error = QString("Unsupported or unreadable source path: %1").arg(absolute);
      return false;
    }
    if (info.isFile() && isGeneratedSdCacheArtifact(info.fileName())) {
      progress(QString("Skipping generated SD cache artifact: %1")
                   .arg(info.fileName()),
               progressStart);
      continue;
    }
    if (!info.isFile() && !info.isDir()) {
      *error = QString("Unsupported filesystem object: %1").arg(absolute);
      return false;
    }

    const QString relative = toFatPath(root.relativeFilePath(absolute));
    if (relative.isEmpty() || relative.startsWith("../") ||
        relative.size() > 240) {
      *error = QString("Path is too long or escapes the selected folder: %1")
                   .arg(relative);
      return false;
    }
    const QString name = relative.section('/', -1);
    QString nameReason;
    if (!isValidFatName(name, &nameReason)) {
      *error = QString("Unsupported FAT filename '%1': %2")
                   .arg(relative, nameReason);
      return false;
    }

    const QString parent = relative.contains('/')
                               ? relative.section('/', 0, -2).normalized(QString::NormalizationForm_C).toCaseFolded()
                               : QString();
    const QString collisionKey = name.normalized(QString::NormalizationForm_C)
                                     .toCaseFolded();
    auto &names = siblingNames[parent];
    if (!names.insert(collisionKey).second) {
      *error = QString("FAT case/Unicode name collision at '%1'").arg(relative);
      return false;
    }

    Entry entry;
    entry.absolutePath = absolute;
    entry.relativePath = relative;
    entry.directory = info.isDir();
    if (entry.directory) {
      // Reserve one cluster for each directory, plus a conservative entry
      // allowance that covers dot entries and long filenames.
      allocated += kClusterBytes;
      const QString parentPath = relative.contains('/')
                                     ? relative.section('/', 0, -2)
                                     : QString();
      // Per-directory capacity is checked below using sibling counts.
      Q_UNUSED(parentPath);
    } else {
      entry.size = static_cast<quint64>(qMax<qint64>(0, info.size()));
      if (entry.size > kFat32MaxFileBytes) {
        *error = QString("File exceeds FAT32's 4 GiB minus 1 byte limit: %1")
                     .arg(relative);
        return false;
      }
      fileBytes += entry.size;
      manifest->largestFileBytes =
          qMax(manifest->largestFileBytes, entry.size);
      allocated += qMax<quint64>(kClusterBytes, roundUp(entry.size, kClusterBytes));
    }

    if (!relative.contains('/')) rootSlots += longNameSlots(name);
    entries.push_back(std::move(entry));
    if ((entries.size() & 31) == 0) {
      progress(QString("Scanning source folder (%1 items)").arg(entries.size()),
               progressStart);
    }
  }

  Q_UNUSED(rootSlots);
  // Add conservative directory-entry cluster slack. The actual mcopy pass
  // remains the authoritative capacity check.
  for (const auto &kv : siblingNames) {
    const quint64 directoryEntries = kv.second.size() * 21ULL + 2;
    allocated += roundUp(directoryEntries * 32ULL, kClusterBytes);
  }

  std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
    const QString ak = a.relativePath.normalized(QString::NormalizationForm_C)
                           .toCaseFolded();
    const QString bk = b.relativePath.normalized(QString::NormalizationForm_C)
                           .toCaseFolded();
    return ak < bk;
  });

  const quint64 totalFiles = static_cast<quint64>(std::count_if(
      entries.begin(), entries.end(), [](const Entry &entry) {
        return !entry.directory;
      }));
  quint64 hashedBytes = 0;
  quint64 lastReportedBytes = 0;
  quint64 hashedFiles = 0;
  const quint64 reportInterval = 16ULL * 1024 * 1024;
  progress(QString("Indexing %1 files (%2 MiB)")
               .arg(totalFiles)
               .arg(fileBytes / (1024 * 1024)),
           progressEnd);

  QCryptographicHash treeHash(QCryptographicHash::Sha256);
  for (const auto &entry : entries) {
    treeHash.addData(entry.directory ? "D\0" : "F\0", 2);
    const QByteArray relative = entry.relativePath.toUtf8();
    treeHash.addData(QByteArray::number(relative.size()));
    treeHash.addData(":", 1);
    treeHash.addData(relative);
    treeHash.addData(":", 1);
    if (entry.directory) {
      treeHash.addData("0:", 2);
    } else {
      const qint64 mtimeMs = QFileInfo(entry.absolutePath).lastModified().toMSecsSinceEpoch();
      treeHash.addData(QByteArray::number(entry.size));
      treeHash.addData(":", 1);
      treeHash.addData(QByteArray::number(mtimeMs));
    }
  }

  manifest->entries = std::move(entries);
  manifest->sha256 = treeHash.result();
  manifest->fileBytes = fileBytes;
  manifest->estimatedAllocatedBytes = allocated;
  manifest->rootDirectorySlots = rootSlots;
  return true;
}

// A cheap restart key: directory entries, sizes, and modification times only.
// Content is hashed by the full preparation path when this key changes.
bool sourceStatKey(const QString &rootPath, QByteArray *key, QString *error,
                   quint64 *entryCount, qint64 *elapsedMs) {
  QElapsedTimer timer;
  timer.start();
  QFileInfo rootInfo(rootPath);
  if (!rootInfo.isDir() || rootInfo.isSymLink()) {
    *error = "Choose an existing Windows directory that is not a symbolic link.";
    return false;
  }
  struct StatEntry { QString relative; bool directory; qint64 size; qint64 mtime; };
  std::vector<StatEntry> entries;
  QDirIterator it(rootPath, QDir::AllEntries | QDir::NoDotAndDotDot |
                                QDir::Hidden | QDir::System,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QString absolute = QDir::cleanPath(it.next());
    const QFileInfo info(absolute);
    if (info.isSymLink() || (!info.isFile() && !info.isDir())) {
      *error = QString("Unsupported source path: %1").arg(absolute);
      return false;
    }
    if (info.isFile() && isGeneratedSdCacheArtifact(info.fileName())) continue;
    entries.push_back({toFatPath(QDir(rootPath).relativeFilePath(absolute)),
                       info.isDir(), info.isFile() ? info.size() : 0,
                       info.lastModified().toMSecsSinceEpoch()});
  }
  std::sort(entries.begin(), entries.end(), [](const StatEntry &a, const StatEntry &b) {
    return a.relative < b.relative;
  });
  QCryptographicHash hash(QCryptographicHash::Sha256);
  for (const auto &entry : entries) {
    hash.addData(entry.directory ? "D:" : "F:");
    hash.addData(entry.relative.toUtf8()); hash.addData(":", 1);
    hash.addData(QByteArray::number(entry.size)); hash.addData(":", 1);
    hash.addData(QByteArray::number(entry.mtime)); hash.addData("\n", 1);
  }
  *key = hash.result();
  if (entryCount) *entryCount = static_cast<quint64>(entries.size());
  if (elapsedMs) *elapsedMs = timer.elapsed();
  return true;
}

QString stableIndexPath(const QString &cacheDirectory, const QString &source) {
  const QByteArray identity = QDir::cleanPath(QFileInfo(source).absoluteFilePath())
                                  .toCaseFolded().toUtf8();
  const QByteArray digest = QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex();
  return QDir(cacheDirectory).filePath("source_" + QString::fromLatin1(digest) + ".json");
}

QString executablePath(const QString &toolsDirectory, const QString &name) {
  const QString bundled = QDir(toolsDirectory).filePath(name + ".exe");
  if (QFileInfo::exists(bundled)) return bundled;
  return QStandardPaths::findExecutable(name + ".exe");
}

bool runTool(const QString &program, const QStringList &arguments,
             const QString &workingDirectory, const std::atomic<bool> &cancel,
             QString *error) {
  if (program.isEmpty()) {
    *error = "The bundled FAT image tools are missing. Rebuild the launcher.";
    return false;
  }
  QProcess process;
  if (!workingDirectory.isEmpty()) process.setWorkingDirectory(workingDirectory);
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.insert("LC_ALL", "C.UTF-8");
  environment.insert("LANG", "C.UTF-8");
  process.setProcessEnvironment(environment);
  process.start(program, arguments);
  if (!process.waitForStarted(5000)) {
    *error = QString("Could not start %1: %2").arg(program, process.errorString());
    return false;
  }
  while (!process.waitForFinished(100)) {
    if (cancel.load()) {
      process.kill();
      process.waitForFinished(3000);
      *error = "SD image preparation was cancelled.";
      return false;
    }
  }
  const QByteArray output = process.readAllStandardOutput();
  const QByteArray errors = process.readAllStandardError();
  if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
    const QString detail = QString::fromLocal8Bit(errors + output).trimmed();
    *error = detail.isEmpty()
                 ? QString("%1 failed with exit code %2").arg(program).arg(process.exitCode())
                 : detail;
    return false;
  }
  return true;
}

bool readAt(QFile &file, quint64 offset, char *data, qint64 length) {
  if (!file.seek(static_cast<qint64>(offset))) return false;
  return file.read(data, length) == length;
}

bool verifyFat32Image(const QString &imagePath, QString *error) {
  QFile image(imagePath);
  const quint64 imageBytes = static_cast<quint64>(image.size());
  if (!image.open(QIODevice::ReadOnly) ||
      imageBytes < kMinFat32CardBytes ||
      (imageBytes % kSectorBytes) != 0) {
    *error = "Generated SD image has the wrong size or cannot be read.";
    return false;
  }
  const quint64 expectedPartitionSectors =
      imageBytes / kSectorBytes - kPartitionStart;
  QByteArray mbr(512, Qt::Uninitialized);
  QByteArray boot(512, Qt::Uninitialized);
  if (!readAt(image, 0, mbr.data(), mbr.size()) ||
      !readAt(image, kPartitionStart * kSectorBytes, boot.data(), boot.size())) {
    *error = "Could not read the generated SD partition and boot sectors.";
    return false;
  }
  const auto u16 = [](const QByteArray &b, int pos) {
    return qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(b.constData() + pos));
  };
  const auto u32 = [](const QByteArray &b, int pos) {
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(b.constData() + pos));
  };
  if (static_cast<uchar>(mbr[510]) != 0x55 || static_cast<uchar>(mbr[511]) != 0xaa ||
      static_cast<uchar>(mbr[450]) != 0x0c || u32(mbr, 454) != kPartitionStart ||
      u32(mbr, 458) != expectedPartitionSectors) {
    *error = "Generated SD image does not contain the expected FAT32 MBR partition.";
    return false;
  }
  const quint16 bytesPerSector = u16(boot, 11);
  const quint8 sectorsPerCluster = static_cast<quint8>(boot[13]);
  const quint16 reserved = u16(boot, 14);
  const quint8 fatCount = static_cast<quint8>(boot[16]);
  const quint32 totalSectors = u16(boot, 19) ? u16(boot, 19) : u32(boot, 32);
  const quint32 fatSectors = u32(boot, 36);
  if (static_cast<uchar>(boot[510]) != 0x55 || static_cast<uchar>(boot[511]) != 0xaa ||
      bytesPerSector != 512 ||
      (sectorsPerCluster != 8 && sectorsPerCluster != 64) ||
      reserved == 0 ||
      fatCount != 2 || u16(boot, 17) != 0 || u16(boot, 22) != 0 ||
      totalSectors != expectedPartitionSectors || fatSectors == 0 ||
      QString::fromLatin1(boot.constData() + 82, 8).trimmed() != "FAT32") {
    *error = "Generated image is not a compatible FAT32 volume or its BPB is invalid.";
    return false;
  }
  const quint32 dataSectors = totalSectors - reserved - fatCount * fatSectors;
  const quint32 clusters = dataSectors / sectorsPerCluster;
  if (clusters < 65525 || clusters > 0x0ffffff5U) {
    *error = "Generated FAT32 cluster count is outside the FAT32 range.";
    return false;
  }
  return true;
}

bool sha256File(const QString &path, QByteArray *digest, QString *error) {
  quint64 ignoredSize = 0;
  return hashFile(path, digest, &ignoredSize, error);
}

bool verifyCopiedFiles(const SourceManifest &manifest, const QString &imagePath,
                       const QString &toolsDirectory, const QString &scratchRoot,
                       const std::atomic<bool> &cancel,
                       const std::function<void(const QString &, int)> &progress,
                       QString *error) {
  const QString mcopy = executablePath(toolsDirectory, "mcopy");
  const QString device = imagePath + "@@" + QString::number(kPartitionStart * kSectorBytes);
  QDir scratch(scratchRoot);
  quint64 verified = 0;
  quint64 fileCount = 0;
  for (const auto &entry : manifest.entries) if (!entry.directory) ++fileCount;
  for (const auto &expected : manifest.entries) {
    if (expected.directory) continue;
    if (cancel.load()) {
      *error = "SD image preparation was cancelled.";
      return false;
    }
    // Use an ASCII host-side filename. The FAT path remains Unicode and is
    // decoded by the bundled UTF-8 mtools manifest; this avoids relying on
    // Windows ANSI filename conversion while extracting long names.
    const QString extractedName = QString("verify_%1.bin").arg(verified, 8, 10, QLatin1Char('0'));
    if (!runTool(mcopy, {"-i", device,
                         QStringLiteral("::/") + expected.relativePath,
                         extractedName},
                 scratchRoot, cancel, error)) {
      *error = QString("Could not read FAT file '%1' back: %2")
                   .arg(expected.relativePath, *error);
      return false;
    }
    const QString extracted = scratch.filePath(extractedName);
    QByteArray digest;
    quint64 size = 0;
    if (!hashFile(extracted, &digest, &size, error)) return false;
    QFile::remove(extracted);
    if (size != expected.size || digest != expected.sha256) {
      *error = QString("FAT readback does not match source file '%1'.")
                   .arg(expected.relativePath);
      return false;
    }
    ++verified;
    if ((verified % 16) == 0 || verified == fileCount) {
      const int percent = fileCount == 0
                              ? 88
                              : 55 + static_cast<int>((verified * 35) / fileCount);
      progress(QString("Verifying file contents (%1/%2)").arg(verified).arg(fileCount),
               percent);
    }
  }
  const QString mdir = executablePath(toolsDirectory, "mdir");
  return runTool(mdir, {"-i", device, "::/"}, scratchRoot, cancel, error);
}

} // namespace

SdCardImagePreparer::SdCardImagePreparer(QString sourceDirectory,
                                         QString cacheDirectory,
                                         QString toolsDirectory,
                                         QObject *parent)
    : QThread(parent), m_sourceDirectory(std::move(sourceDirectory)),
      m_cacheDirectory(std::move(cacheDirectory)),
      m_toolsDirectory(std::move(toolsDirectory)) {}

void SdCardImagePreparer::cancel() {
  m_cancelRequested.store(true);
}

bool SdCardImagePreparer::deleteIndexedImage(const QString &cacheDirectory,
                                             const QString &sourceDirectory,
                                             QString *error) {
  const QString indexPath = stableIndexPath(cacheDirectory, sourceDirectory);
  QFile indexFile(indexPath);
  if (!indexFile.exists()) return true;
  if (!indexFile.open(QIODevice::ReadOnly)) {
    if (error) *error = QString("Could not read SD image index '%1': %2")
                            .arg(indexPath, indexFile.errorString());
    return false;
  }
  QJsonParseError parseError;
  const QJsonDocument document = QJsonDocument::fromJson(indexFile.readAll(), &parseError);
  indexFile.close();
  if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
    if (error) *error = QString("SD image index is invalid: %1").arg(indexPath);
    return false;
  }
  const QString imagePath = document.object().value("image_path").toString();
  if (!imagePath.isEmpty() && QFileInfo::exists(imagePath)) {
    const QString cacheRoot = QDir(cacheDirectory).canonicalPath();
    const QString imageCanonical = QFileInfo(imagePath).canonicalFilePath();
    const QString prefix = QDir(cacheRoot).filePath("");
    if (cacheRoot.isEmpty() || imageCanonical.isEmpty() ||
        !(imageCanonical.startsWith(prefix, Qt::CaseInsensitive) ||
          imageCanonical.compare(cacheRoot, Qt::CaseInsensitive) == 0)) {
      if (error) *error = "Refusing to delete the indexed SD image because it is outside the configured SD storage folder.";
      return false;
    }
    if (!QFile::remove(imagePath)) {
      if (error) *error = QString("Could not delete SD image '%1'. Close anything using it and retry.").arg(imagePath);
      return false;
    }
  }
  if (!QFile::remove(indexPath)) {
    if (error) *error = QString("Could not remove SD image index '%1'.").arg(indexPath);
    return false;
  }
  return true;
}

void SdCardImagePreparer::run() {
  QElapsedTimer preparationTimer;
  preparationTimer.start();
  QElapsedTimer hashTimer;
  quint64 hashedSourceBytes = 0;
  qint64 sourceHashMilliseconds = 0;
  int hashPasses = 0;
  auto progress = [this](const QString &status, int percent) {
    emit progressChanged(status, qBound(0, percent, 100));
  };
  QString error;
  QDir cache(m_cacheDirectory);
  if (!cache.mkpath(".")) {
    emit preparationFinished(false, {}, "Could not create the SD image cache directory.");
    return;
  }
  QByteArray statKey;
  quint64 statEntriesScanned = 0;
  qint64 statScanMilliseconds = 0;
  if (!sourceStatKey(m_sourceDirectory, &statKey, &error,
                     &statEntriesScanned, &statScanMilliseconds)) {
    emit preparationFinished(false, {}, error);
    return;
  }
  const QString indexPath = stableIndexPath(m_cacheDirectory, m_sourceDirectory);
  QFile indexFile(indexPath);
  if (indexFile.open(QIODevice::ReadOnly)) {
    const QJsonObject index = QJsonDocument::fromJson(indexFile.readAll()).object();
    const QString imagePath = index.value("image_path").toString();
    QString verifyError;
    const bool sameSource =
        index.value("source_stat_sha256").toString().toLatin1() == statKey.toHex();
    if (imagePath.isEmpty()) {
      emit preparationFinished(false, {}, "IMAGE_INVALID: stable source index has no image path.");
      return;
    }
    if (!QFileInfo::exists(imagePath)) {
      emit preparationFinished(false, {},
                               "IMAGE_MISSING: indexed SD image is missing: " + imagePath);
      return;
    }
    QElapsedTimer validationTimer;
    validationTimer.start();
    if (!verifyFat32Image(imagePath, &verifyError)) {
      emit preparationFinished(false, {},
                               "IMAGE_INVALID: indexed SD image failed FAT32 validation: " + verifyError);
      return;
    }
    const QString mdir = executablePath(m_toolsDirectory, "mdir");
    const QString device = imagePath + "@@" + QString::number(kPartitionStart * kSectorBytes);
    if (!runTool(mdir, {"-i", device, "::/"}, {}, m_cancelRequested, &verifyError)) {
      emit preparationFinished(false, {},
                               "IMAGE_INVALID: indexed SD image directory check failed: " + verifyError);
      return;
    }
    if (!sameSource) {
      LOG_LAUNCHER_WARN("SdCardImagePreparer: source metadata changed; reusing '{}' "
                        "without importing files (SYNC_PENDING); {} metadata entries, "
                        "{} ms scan, {} ms validation, 0 content bytes hashed, {} ms total",
                        imagePath.toStdString(), statEntriesScanned,
                        statScanMilliseconds, validationTimer.elapsed(),
                        preparationTimer.elapsed());
      emit preparationFinished(
          true, imagePath,
          "SYNC_PENDING: host source metadata changed. Existing SD image reused; "
          "no host files were synchronized.");
      return;
    }
    LOG_LAUNCHER_INFO("SdCardImagePreparer: reused stable SD image '{}' with "
                      "0 source-content bytes hashed; {} metadata entries scanned "
                      "in {} ms, validation {} ms, total {} ms",
                      imagePath.toStdString(), statEntriesScanned,
                      statScanMilliseconds, validationTimer.elapsed(),
                      preparationTimer.elapsed());
    emit preparationFinished(true, imagePath, {});
    return;
  }
  SourceManifest manifest;
  progress("Scanning and hashing the selected folder", 2);
  hashTimer.start();
  if (!hashSourceTree(m_sourceDirectory, &manifest, m_cancelRequested, &error,
                      progress, 2, 16)) {
    LOG_LAUNCHER_WARN("SdCardImagePreparer: source hash failed after {} ms; "
                      "{} bytes reached before failure: {}",
                      hashTimer.elapsed(), manifest.fileBytes,
                      error.toStdString());
    emit preparationFinished(false, {}, error);
    return;
  }
  sourceHashMilliseconds += hashTimer.elapsed();
  hashedSourceBytes += manifest.fileBytes;
  ++hashPasses;
  LOG_LAUNCHER_INFO("SdCardImagePreparer: source hash pass {} read {} bytes "
                    "in {} ms across {} files",
                    hashPasses, manifest.fileBytes, hashTimer.elapsed(),
                    manifest.entries.size());

  if (m_cancelRequested.load()) {
    emit preparationFinished(false, {}, "SD image preparation was cancelled.");
    return;
  }

  const QByteArray manifestHex = manifest.sha256.toHex();
  const QString metadataPath = cache.filePath("manifest_" + QString::fromLatin1(manifestHex) + ".json");
  QFile metadataFile(metadataPath);
  if (metadataFile.open(QIODevice::ReadOnly)) {
    const QJsonDocument doc = QJsonDocument::fromJson(metadataFile.readAll());
    const QJsonObject obj = doc.object();
    const QString cachedImage = obj.value("image_path").toString();
    QString cacheError;
    if (obj.value("source_sha256").toString().toLatin1() == manifestHex &&
        QFileInfo(cachedImage).size() >= static_cast<qint64>(kMinFat32CardBytes) &&
        verifyFat32Image(cachedImage, &cacheError)) {
      const QString mdir = executablePath(m_toolsDirectory, "mdir");
      const QString device = cachedImage + "@@" + QString::number(kPartitionStart * kSectorBytes);
      if (runTool(mdir, {"-i", device, "::/"}, {}, m_cancelRequested, &cacheError)) {
        QJsonObject stableIndex;
        stableIndex.insert("source_stat_sha256", QString::fromLatin1(statKey.toHex()));
        stableIndex.insert("image_path", cachedImage);
        QSaveFile stableOut(indexPath);
        if (!stableOut.open(QIODevice::WriteOnly) ||
            stableOut.write(QJsonDocument(stableIndex).toJson(QJsonDocument::Compact)) < 0 ||
            !stableOut.commit()) {
          LOG_LAUNCHER_WARN("SdCardImagePreparer: legacy image reused but stable index "
                            "migration failed; next startup may hash source contents again: {}",
                            stableOut.errorString().toStdString());
        }
        progress("SD card ready (reusing verified image)", 100);
        LOG_LAUNCHER_INFO("SdCardImagePreparer: reused verified SD image after "
                          "{} hash pass(es), {} bytes hashed in {} ms; total "
                          "preparation time {} ms",
                          hashPasses, hashedSourceBytes,
                          sourceHashMilliseconds,
                          preparationTimer.elapsed());
        emit preparationFinished(true, cachedImage, {});
        return;
      }
    }
  }
  // Release the Windows read handle before QSaveFile atomically replaces this
  // manifest later in the run. Keeping it open can make the final rename fail.
  metadataFile.close();

  QStorageInfo storage(m_cacheDirectory);
  // The candidate card stores the full file set, while verification extracts
  // one file at a time. Reserve space for the card plus the largest temporary
  // readback file, rather than counting the entire source set twice.
  const quint64 requiredFree = manifest.estimatedAllocatedBytes +
                               manifest.largestFileBytes +
                               128ULL * 1024 * 1024 + kVerifyReserveBytes;
  if (!storage.isValid() || !storage.isReady() || storage.bytesAvailable() < 0 ||
      static_cast<quint64>(storage.bytesAvailable()) < requiredFree) {
    emit preparationFinished(false, {},
        QString("Not enough free disk space. Need approximately %1 MiB for the "
                "SD image, largest temporary readback file, and safety margin.")
            .arg((requiredFree + 1024 * 1024 - 1) / (1024 * 1024)));
    return;
  }

  QTemporaryDir staging(cache.filePath(".sdcard-candidate-XXXXXX"));
  staging.setAutoRemove(true);
  if (!staging.isValid()) {
    emit preparationFinished(false, {}, "Could not create a temporary SD image workspace.");
    return;
  }
  const QString candidatePath = QDir(staging.path()).filePath("candidate.raw");
  QFile candidate(candidatePath);
  if (!candidate.open(QIODevice::ReadWrite)) {
    emit preparationFinished(false, {},
        QString("Could not create the SD image candidate at '%1': %2")
            .arg(candidatePath, candidate.errorString()));
    return;
  }
  if (!markSparse(candidate, &error)) {
    candidate.close();
    emit preparationFinished(false, {}, error);
    return;
  }
  const quint64 cardBytes = computeCardBytes(manifest.estimatedAllocatedBytes);
  const quint64 partitionSectors = cardBytes / kSectorBytes - kPartitionStart;
  const quint8 sectorsPerCluster = sectorsPerClusterForCard(cardBytes);

  if (!candidate.resize(cardBytes)) {
    emit preparationFinished(false, {},
        QString("Could not size the sparse %1 MiB SD image candidate at '%2': %3")
            .arg(cardBytes / (1024 * 1024))
            .arg(candidatePath, candidate.errorString()));
    return;
  }

  QByteArray mbr(512, '\0');
  mbr[446 + 1] = static_cast<char>(0xfe); // LBA-only protective CHS values
  mbr[446 + 2] = static_cast<char>(0xff);
  mbr[446 + 3] = static_cast<char>(0xff);
  mbr[450] = static_cast<char>(0x0c); // FAT32 with LBA
  mbr[446 + 5] = static_cast<char>(0xfe);
  mbr[446 + 6] = static_cast<char>(0xff);
  mbr[446 + 7] = static_cast<char>(0xff);
  qToLittleEndian<quint32>(kPartitionStart, reinterpret_cast<uchar *>(mbr.data() + 454));
  qToLittleEndian<quint32>(static_cast<quint32>(partitionSectors), reinterpret_cast<uchar *>(mbr.data() + 458));
  mbr[510] = static_cast<char>(0x55);
  mbr[511] = static_cast<char>(0xaa);
  if (candidate.write(mbr) != mbr.size() || !candidate.flush()) {
    emit preparationFinished(false, {}, "Could not write the SD partition table.");
    return;
  }
  candidate.close();

  const QString mformat = executablePath(m_toolsDirectory, "mformat");
  const QString mcopy = executablePath(m_toolsDirectory, "mcopy");
  const QString mmd = executablePath(m_toolsDirectory, "mmd");
  const QString device = candidatePath + "@@" + QString::number(kPartitionStart * kSectorBytes);
  progress(QString("Formatting a sparse %1 MiB FAT32 card")
               .arg(cardBytes / (1024 * 1024)), 18);
  if (!runTool(mformat,
               {"-i", device, "-H", QString::number(kPartitionStart),
                "-F", "-c", QString::number(sectorsPerCluster), "-v", "NATIVE_SD", "::"},
               {}, m_cancelRequested, &error)) {
    emit preparationFinished(false, {}, error);
    return;
  }
  if (!verifyFat32Image(candidatePath, &error)) {
    emit preparationFinished(false, {}, error);
    return;
  }

  std::vector<const Entry *> directories;
  std::map<QString, std::vector<const Entry *>> filesByParent;
  for (const auto &entry : manifest.entries) {
    if (entry.directory) directories.push_back(&entry);
    else {
      const QString parent = entry.relativePath.contains('/')
                                 ? entry.relativePath.section('/', 0, -2)
                                 : QString();
      filesByParent[parent].push_back(&entry);
    }
  }
  std::sort(directories.begin(), directories.end(), [](const Entry *a, const Entry *b) {
    const int da = a->relativePath.count('/');
    const int db = b->relativePath.count('/');
    return da == db ? a->relativePath < b->relativePath : da < db;
  });

  progress("Creating folders", 22);
  for (const Entry *directory : directories) {
    if (m_cancelRequested.load()) {
      emit preparationFinished(false, {}, "SD image preparation was cancelled.");
      return;
    }
    if (!runTool(mmd, {"-i", device, "::/" + directory->relativePath},
                 {}, m_cancelRequested, &error)) {
      emit preparationFinished(false, {}, error);
      return;
    }
  }

  quint64 copied = 0;
  quint64 fileCount = 0;
  for (const auto &kv : filesByParent) fileCount += kv.second.size();
  for (const auto &group : filesByParent) {
    const auto &files = group.second;
    const QString target = group.first.isEmpty() ? "::/" : "::/" + group.first;
    for (int begin = 0; begin < static_cast<int>(files.size()); begin += kCopyBatchSize) {
      if (m_cancelRequested.load()) {
        emit preparationFinished(false, {}, "SD image preparation was cancelled.");
        return;
      }
      QStringList arguments{"-i", device, "-m"};
      const int end = qMin(begin + kCopyBatchSize, static_cast<int>(files.size()));
      for (int i = begin; i < end; ++i) arguments << files[i]->absolutePath;
      arguments << target;
      if (!runTool(mcopy, arguments, {}, m_cancelRequested, &error)) {
        emit preparationFinished(false, {}, error);
        return;
      }
      copied += static_cast<quint64>(end - begin);
      progress(QString("Copying files (%1/%2)").arg(copied).arg(fileCount),
               fileCount == 0 ? 50 : 22 + static_cast<int>((copied * 28) / fileCount));
    }
  }

  SourceManifest finalManifest;
  progress("Checking the source folder did not change", 52);
  hashTimer.restart();
  const bool finalHashSucceeded =
      hashSourceTree(m_sourceDirectory, &finalManifest, m_cancelRequested,
                     &error, progress, 52, 54);
  sourceHashMilliseconds += hashTimer.elapsed();
  hashedSourceBytes += finalManifest.fileBytes;
  if (finalHashSucceeded) ++hashPasses;
  LOG_LAUNCHER_INFO("SdCardImagePreparer: source verification hash pass {} "
                    "read {} bytes in {} ms",
                    hashPasses, finalManifest.fileBytes, hashTimer.elapsed());
  if (!finalHashSucceeded ||
      finalManifest.sha256 != manifest.sha256) {
    emit preparationFinished(false, {}, error.isEmpty()
        ? "The source folder changed during image preparation; retry after it is stable."
        : error);
    return;
  }

  if (!verifyFat32Image(candidatePath, &error)) {
    emit preparationFinished(false, {}, error);
    return;
  }

  progress("Finalizing the sparse SD image", 94);
  const QString finalName = QString("sdcard32_%1.raw")
                                .arg(QString::fromLatin1(manifestHex));
  const QString finalPath = cache.filePath(finalName);
  if (QFileInfo::exists(finalPath)) {
    QString ignored;
    if (QFileInfo(finalPath).size() < static_cast<qint64>(kMinFat32CardBytes) ||
        !verifyFat32Image(finalPath, &ignored)) {
      emit preparationFinished(false, {}, "A conflicting image already occupies the verified cache name.");
      return;
    }
  } else if (!QFile::rename(candidatePath, finalPath)) {
    emit preparationFinished(false, {}, "Could not atomically activate the verified SD image.");
    return;
  }

  QJsonObject metadata;
  metadata.insert("source_sha256", QString::fromLatin1(manifestHex));
  metadata.insert("image_format", "FAT32");
  metadata.insert("virtual_capacity_bytes", static_cast<qint64>(cardBytes));
  metadata.insert("image_path", finalPath);
  metadata.insert("file_count", static_cast<qint64>(fileCount));
  metadata.insert("file_bytes", static_cast<qint64>(manifest.fileBytes));
  QSaveFile metadataOut(metadataPath);
  if (!metadataOut.open(QIODevice::WriteOnly) ||
      metadataOut.write(QJsonDocument(metadata).toJson(QJsonDocument::Compact)) < 0 ||
      !metadataOut.commit()) {
    emit preparationFinished(false, {}, "The image is valid, but its reuse metadata could not be saved.");
    return;
  }

  QJsonObject stableIndex;
  stableIndex.insert("source_stat_sha256", QString::fromLatin1(statKey.toHex()));
  stableIndex.insert("image_path", finalPath);
  QSaveFile stableOut(indexPath);
  if (!stableOut.open(QIODevice::WriteOnly) ||
      stableOut.write(QJsonDocument(stableIndex).toJson(QJsonDocument::Compact)) < 0 ||
      !stableOut.commit()) {
    LOG_LAUNCHER_WARN("SdCardImagePreparer: could not save stable source index '{}'; "
                      "next startup may perform a full source hash", indexPath.toStdString());
  }

  LOG_LAUNCHER_INFO("SdCardImagePreparer: prepared SD image '{}' after {} "
                    "hash pass(es), {} source bytes hashed in {} ms; total "
                    "preparation time {} ms",
                    finalPath.toStdString(), hashPasses, hashedSourceBytes,
                    sourceHashMilliseconds, preparationTimer.elapsed());

  progress("SD card ready", 100);
  emit preparationFinished(true, finalPath, {});
}

bool SdCardImagePreparer::syncDeletedFilesFromSdImage(
    const QString &sourceDirectory, const QString &imagePath,
    const QString &toolsDirectory, QString *error) {
  if (sourceDirectory.isEmpty() || imagePath.isEmpty() ||
      !QFileInfo::exists(sourceDirectory) || !QFileInfo::exists(imagePath)) {
    return true;
  }

  const QString mdir = executablePath(toolsDirectory, "mdir");
  const QString device =
      imagePath + "@@" + QString::number(kPartitionStart * kSectorBytes);
  QProcess proc;
  proc.start(mdir, {"-/", "-b", "-i", device, "::/"});
  if (!proc.waitForStarted(5000) || !proc.waitForFinished(30000) ||
      proc.exitCode() != 0) {
    if (error) {
      *error = QString("mdir failed during shutdown sync-back: %1")
                   .arg(QString::fromUtf8(proc.readAllStandardError()).trimmed());
    }
    return false;
  }
  const QByteArray output = proc.readAllStandardOutput();

  QSet<QString> presentLower;
  const QStringList lines =
      QString::fromUtf8(output).split('\n', Qt::SkipEmptyParts);
  for (QString line : lines) {
    line = line.trimmed();
    if (!line.startsWith("::/")) continue;
    line.remove(0, 3);
    if (line.isEmpty() || line.endsWith('/')) continue;
    presentLower.insert(toFatPath(line).toLower());
  }

  QDir root(sourceDirectory);
  QDirIterator it(sourceDirectory, QDir::Files, QDirIterator::Subdirectories);
  int removedCount = 0;
  while (it.hasNext()) {
    it.next();
    const QString absPath = it.filePath();
    const QString relPath = toFatPath(root.relativeFilePath(absPath));
    if (relPath.isEmpty()) continue;
    if (!presentLower.contains(relPath.toLower())) {
      if (QFile::remove(absPath)) {
        ++removedCount;
      }
    }
  }
  if (removedCount > 0) {
    LOG_LAUNCHER_INFO(
        "SdCardImagePreparer: shutdown sync-back removed {} deleted file(s) from '{}'",
        removedCount, sourceDirectory.toStdString());
  }
  return true;
}
