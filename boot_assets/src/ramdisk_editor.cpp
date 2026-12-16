#include "boot_assets/ramdisk_editor.h"

#include <zlib.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace boot_assets {

namespace {

bool parseHex8(const uint8_t* ptr, uint32_t& outVal) {
    char buf[9] = {};
    std::memcpy(buf, ptr, 8);
    char* endPtr = nullptr;
    unsigned long parsed = std::strtoul(buf, &endPtr, 16);
    if (endPtr != buf + 8) {
        return false;
    }
    outVal = static_cast<uint32_t>(parsed);
    return true;
}

std::string normalizeEntryName(std::string name) {
    while (!name.empty() && name.front() == '/') {
        name.erase(name.begin());
    }
    return name;
}

bool decompressGzipOrRaw(const std::vector<uint8_t>& input,
                         std::vector<uint8_t>& output,
                         std::string* errorOut) {
    if (input.empty()) {
        if (errorOut) *errorOut = "Input ramdisk file is empty.";
        return false;
    }
    // Raw uncompressed CPIO newc magic
    if (input.size() >= 6 &&
        (std::memcmp(input.data(), "070701", 6) == 0 ||
         std::memcmp(input.data(), "070702", 6) == 0)) {
        output = input;
        return true;
    }

    z_stream zs{};
    if (inflateInit2(&zs, 15 + 32) != Z_OK) {
        if (errorOut) *errorOut = "inflateInit2 failed.";
        return false;
    }

    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(input.data()));
    zs.avail_in = static_cast<uInt>(input.size());

    uint8_t chunk[65536];
    int ret = Z_OK;
    do {
        zs.next_out = chunk;
        zs.avail_out = sizeof(chunk);
        ret = inflate(&zs, 0);
        if (output.size() < zs.total_out) {
            const size_t have = sizeof(chunk) - zs.avail_out;
            output.insert(output.end(), chunk, chunk + have);
        }
    } while (ret == Z_OK);

    inflateEnd(&zs);
    if (ret != Z_STREAM_END) {
        if (errorOut) *errorOut = "Gzip decompression failed (corrupt or unsupported compression).";
        return false;
    }
    return true;
}

bool compressGzip(const std::vector<uint8_t>& input,
                  std::vector<uint8_t>& output,
                  std::string* errorOut) {
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        if (errorOut) *errorOut = "deflateInit2 failed.";
        return false;
    }
    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(input.data()));
    zs.avail_in = static_cast<uInt>(input.size());

    uint8_t chunk[65536];
    int ret = Z_OK;
    do {
        zs.next_out = chunk;
        zs.avail_out = sizeof(chunk);
        ret = deflate(&zs, Z_FINISH);
        const size_t have = sizeof(chunk) - zs.avail_out;
        output.insert(output.end(), chunk, chunk + have);
    } while (ret == Z_OK);

    deflateEnd(&zs);
    if (ret != Z_STREAM_END) {
        if (errorOut) *errorOut = "Gzip compression failed.";
        return false;
    }
    return true;
}

void appendCpioHeader(std::vector<uint8_t>& out,
                      const CpioEntry& entry,
                      uint32_t namesizeWithNull,
                      uint32_t filesize) {
    char hdr[111] = {};
    std::snprintf(
        hdr, sizeof(hdr),
        "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
        entry.ino, entry.mode, entry.uid, entry.gid, entry.nlink, entry.mtime,
        filesize, entry.devmajor, entry.devminor, entry.rdevmajor, entry.rdevminor,
        namesizeWithNull, 0u);
    out.insert(out.end(), hdr, hdr + 110);
}

void padTo4(std::vector<uint8_t>& out) {
    while (out.size() % 4 != 0) {
        out.push_back(0);
    }
}

} // namespace

bool RamdiskEditor::loadFromGzipFile(const std::filesystem::path& path, std::string* errorOut) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        if (errorOut) *errorOut = "Failed to open ramdisk file: " + path.string();
        return false;
    }
    const auto sz = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> compressed(static_cast<size_t>(sz));
    if (sz > 0 && !in.read(reinterpret_cast<char*>(compressed.data()), sz)) {
        if (errorOut) *errorOut = "Failed to read ramdisk file.";
        return false;
    }

    std::vector<uint8_t> rawCpio;
    if (!decompressGzipOrRaw(compressed, rawCpio, errorOut)) {
        return false;
    }
    return loadFromCpioBytes(rawCpio, errorOut);
}

bool RamdiskEditor::loadFromCpioBytes(const std::vector<uint8_t>& cpioBytes, std::string* errorOut) {
    m_entries.clear();
    m_nextIno = 1000;
    size_t pos = 0;

    while (pos + 110 <= cpioBytes.size()) {
        const uint8_t* h = cpioBytes.data() + pos;
        if (std::memcmp(h, "070701", 6) != 0 && std::memcmp(h, "070702", 6) != 0) {
            if (m_entries.empty()) {
                if (errorOut) *errorOut = "Invalid CPIO newc header magic.";
                return false;
            }
            break;
        }

        CpioEntry e;
        uint32_t filesize = 0;
        uint32_t namesize = 0;
        if (!parseHex8(h + 6, e.ino) ||
            !parseHex8(h + 14, e.mode) ||
            !parseHex8(h + 22, e.uid) ||
            !parseHex8(h + 30, e.gid) ||
            !parseHex8(h + 38, e.nlink) ||
            !parseHex8(h + 46, e.mtime) ||
            !parseHex8(h + 54, filesize) ||
            !parseHex8(h + 62, e.devmajor) ||
            !parseHex8(h + 70, e.devminor) ||
            !parseHex8(h + 78, e.rdevmajor) ||
            !parseHex8(h + 86, e.rdevminor) ||
            !parseHex8(h + 94, namesize)) {
            if (errorOut) *errorOut = "Corrupt hex field in CPIO header.";
            return false;
        }

        pos += 110;
        if (namesize == 0 || pos + namesize > cpioBytes.size()) {
            if (errorOut) *errorOut = "Truncated CPIO filename.";
            return false;
        }

        const size_t strLen = namesize > 0 ? namesize - 1 : 0;
        e.name.assign(reinterpret_cast<const char*>(cpioBytes.data() + pos), strLen);
        pos += namesize;
        while (pos % 4 != 0) ++pos;

        if (e.name == "TRAILER!!!") {
            break;
        }

        if (pos + filesize > cpioBytes.size()) {
            if (errorOut) *errorOut = "Truncated CPIO entry data for " + e.name;
            return false;
        }
        e.data.assign(cpioBytes.begin() + static_cast<std::ptrdiff_t>(pos),
                      cpioBytes.begin() + static_cast<std::ptrdiff_t>(pos + filesize));
        pos += filesize;
        while (pos % 4 != 0) ++pos;

        m_nextIno = std::max(m_nextIno, e.ino + 1);
        m_entries.push_back(std::move(e));
    }

    return !m_entries.empty();
}

std::vector<uint8_t> RamdiskEditor::serializeCpioBytes() const {
    std::vector<uint8_t> out;
    out.reserve(1024 * 1024);

    for (const auto& e : m_entries) {
        const uint32_t namesize = static_cast<uint32_t>(e.name.size() + 1);
        const uint32_t filesize = static_cast<uint32_t>(e.data.size());
        appendCpioHeader(out, e, namesize, filesize);
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.push_back(0);
        padTo4(out);
        if (filesize > 0) {
            out.insert(out.end(), e.data.begin(), e.data.end());
            padTo4(out);
        }
    }

    CpioEntry trailer;
    trailer.ino = 0;
    trailer.mode = 0;
    trailer.nlink = 1;
    trailer.name = "TRAILER!!!";
    appendCpioHeader(out, trailer, static_cast<uint32_t>(trailer.name.size() + 1), 0);
    out.insert(out.end(), trailer.name.begin(), trailer.name.end());
    out.push_back(0);
    padTo4(out);
    while (out.size() % 512 != 0) {
        out.push_back(0);
    }
    return out;
}

bool RamdiskEditor::saveToGzipFile(const std::filesystem::path& path,
                                   bool createBackup,
                                   std::string* errorOut) const {
    if (createBackup && std::filesystem::exists(path)) {
        std::filesystem::path bakPath = path;
        bakPath += ".bak";
        if (!std::filesystem::exists(bakPath)) {
            std::error_code ec;
            std::filesystem::copy_file(path, bakPath, ec);
            if (ec) {
                if (errorOut) *errorOut = "Failed to create backup: " + ec.message();
                return false;
            }
        }
    }

    const std::vector<uint8_t> cpioBytes = serializeCpioBytes();
    std::vector<uint8_t> gzBytes;
    if (!compressGzip(cpioBytes, gzBytes, errorOut)) {
        return false;
    }

    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (errorOut) *errorOut = "Failed to write temporary ramdisk: " + tmpPath.string();
            return false;
        }
        out.write(reinterpret_cast<const char*>(gzBytes.data()),
                  static_cast<std::streamsize>(gzBytes.size()));
        if (!out) {
            if (errorOut) *errorOut = "I/O error writing temporary ramdisk.";
            return false;
        }
    }

    std::error_code ec;
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::filesystem::copy_file(tmpPath, path, std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(tmpPath, ec);
        if (ec) {
            if (errorOut) *errorOut = "Failed to replace target ramdisk: " + ec.message();
            return false;
        }
    }
    return true;
}

const CpioEntry* RamdiskEditor::findEntry(const std::string& name) const {
    const std::string target = normalizeEntryName(name);
    for (const auto& e : m_entries) {
        if (normalizeEntryName(e.name) == target) {
            return &e;
        }
    }
    return nullptr;
}

CpioEntry* RamdiskEditor::findEntryMutable(const std::string& name) {
    const std::string target = normalizeEntryName(name);
    for (auto& e : m_entries) {
        if (normalizeEntryName(e.name) == target) {
            return &e;
        }
    }
    return nullptr;
}

void RamdiskEditor::upsertFile(const std::string& name,
                               const std::vector<uint8_t>& content,
                               uint32_t mode) {
    const std::string norm = normalizeEntryName(name);
    if (auto* existing = findEntryMutable(norm)) {
        existing->data = content;
        existing->mode = mode;
        return;
    }
    CpioEntry entry;
    entry.ino = m_nextIno++;
    entry.mode = mode;
    entry.nlink = 1;
    entry.name = norm;
    entry.data = content;
    m_entries.push_back(std::move(entry));
}

void RamdiskEditor::upsertTextFile(const std::string& name,
                                   const std::string& text,
                                   uint32_t mode) {
    upsertFile(name, std::vector<uint8_t>(text.begin(), text.end()), mode);
}

bool RamdiskEditor::removeEntry(const std::string& name) {
    const std::string target = normalizeEntryName(name);
    const size_t before = m_entries.size();
    m_entries.erase(
        std::remove_if(m_entries.begin(), m_entries.end(),
                       [&target](const CpioEntry& e) {
                           return normalizeEntryName(e.name) == target;
                       }),
        m_entries.end());
    return m_entries.size() != before;
}

bool RamdiskEditor::validateFstabSyntax(const std::string& text, std::string* errorOut) {
    std::istringstream ss(text);
    std::string line;
    int lineNum = 0;
    int validEntries = 0;
    while (std::getline(ss, line)) {
        lineNum++;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t firstNonWs = line.find_first_not_of(" \t");
        if (firstNonWs == std::string::npos || line[firstNonWs] == '#') {
            continue;
        }
        std::istringstream row(line);
        std::string src, mnt, type, mntFlags, fsMgrFlags;
        if (!(row >> src >> mnt >> type >> mntFlags >> fsMgrFlags)) {
            if (errorOut) {
                *errorOut = "Line " + std::to_string(lineNum) +
                            " does not have all 5 fstab columns (<src> <mnt> <type> <mnt_flags> <fs_mgr_flags>).";
            }
            return false;
        }
        if (mnt.empty() || mnt[0] != '/') {
            if (errorOut) {
                *errorOut = "Line " + std::to_string(lineNum) +
                            " mount point must start with '/': " + mnt;
            }
            return false;
        }
        validEntries++;
    }
    if (validEntries == 0) {
        if (errorOut) *errorOut = "fstab contains no active mount entries.";
        return false;
    }
    return true;
}

bool RamdiskEditor::restoreBackup(const std::filesystem::path& ramdiskPath, std::string* errorOut) {
    std::filesystem::path bakPath = ramdiskPath;
    bakPath += ".bak";
    if (!std::filesystem::exists(bakPath)) {
        if (errorOut) *errorOut = "Backup file does not exist: " + bakPath.string();
        return false;
    }
    std::error_code ec;
    std::filesystem::copy_file(bakPath, ramdiskPath, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        if (errorOut) *errorOut = "Failed to restore backup: " + ec.message();
        return false;
    }
    return true;
}

} // namespace boot_assets
