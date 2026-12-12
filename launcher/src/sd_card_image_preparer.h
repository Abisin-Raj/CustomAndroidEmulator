#pragma once

#include <QThread>
#include <QString>
#include <atomic>

class SdCardImagePreparer final : public QThread {
  Q_OBJECT
public:
  SdCardImagePreparer(QString sourceDirectory, QString cacheDirectory,
                      QString toolsDirectory, QObject *parent = nullptr);
  void cancel();
  static bool deleteIndexedImage(const QString &cacheDirectory,
                                 const QString &sourceDirectory,
                                 QString *error = nullptr);
  static bool syncDeletedFilesFromSdImage(const QString &sourceDirectory,
                                            const QString &imagePath,
                                            const QString &toolsDirectory,
                                            QString *error = nullptr);

signals:
  void progressChanged(const QString &status, int percent);
  void preparationFinished(bool success, const QString &imagePath,
                           const QString &error);

protected:
  void run() override;

private:
  QString m_sourceDirectory;
  QString m_cacheDirectory;
  QString m_toolsDirectory;
  std::atomic<bool> m_cancelRequested{false};
};
