#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace boot_assets {

struct CpioEntry {
    uint32_t ino = 1;
    uint32_t mode = 0100644;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint32_t nlink = 1;
    uint32_t mtime = 0;
    uint32_t devmajor = 0;
    uint32_t devminor = 0;
    uint32_t rdevmajor = 0;
    uint32_t rdevminor = 0;
    std::string name;
    std::vector<uint8_t> data;

    bool isDirectory() const { return (mode & 0170000u) == 0040000u; }
    bool isSymlink() const { return (mode & 0170000u) == 0120000u; }
    bool isRegularFile() const { return (mode & 0170000u) == 0100000u; }
};

class RamdiskEditor {
public:
    bool loadFromGzipFile(const std::filesystem::path& path, std::string* errorOut = nullptr);
    bool loadFromCpioBytes(const std::vector<uint8_t>& cpioBytes, std::string* errorOut = nullptr);

    bool saveToGzipFile(const std::filesystem::path& path,
                        bool createBackup = true,
                        std::string* errorOut = nullptr) const;
    std::vector<uint8_t> serializeCpioBytes() const;

    const std::vector<CpioEntry>& entries() const { return m_entries; }
    std::vector<CpioEntry>& entries() { return m_entries; }
    const CpioEntry* findEntry(const std::string& name) const;
    CpioEntry* findEntryMutable(const std::string& name);

    void upsertFile(const std::string& name,
                    const std::vector<uint8_t>& content,
                    uint32_t mode = 0100644);
    void upsertTextFile(const std::string& name,
                        const std::string& text,
                        uint32_t mode = 0100644);
    bool removeEntry(const std::string& name);

    static bool validateFstabSyntax(const std::string& text, std::string* errorOut = nullptr);
    static bool restoreBackup(const std::filesystem::path& ramdiskPath, std::string* errorOut = nullptr);

private:
    std::vector<CpioEntry> m_entries;
    uint32_t m_nextIno = 1000;
};

} // namespace boot_assets
