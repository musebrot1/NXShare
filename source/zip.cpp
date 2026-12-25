#include "zip.hpp"
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include <sys/socket.h>
#include <sstream>
#include <time.h>

static uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    crc = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static bool sendAll(int sock, const void* data, size_t len) {
    const char* p = (const char*)data;
    size_t sent = 0;
    while (sent < len) {
        ssize_t r = send(sock, p + sent, len - sent, 0);
        if (r <= 0) return false;
        sent += (size_t)r;
    }
    return true;
}

static void put16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back((uint8_t)(v & 0xFF));
    out.push_back((uint8_t)((v >> 8) & 0xFF));
}

static void put32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back((uint8_t)(v & 0xFF));
    out.push_back((uint8_t)((v >> 8) & 0xFF));
    out.push_back((uint8_t)((v >> 16) & 0xFF));
    out.push_back((uint8_t)((v >> 24) & 0xFF));
}

static std::string sanitizeZipName(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (unsigned char c : in) {
        if (c < 32 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|')
            out += '_';
        else
            out += (char)c;
    }
    if (out.empty()) out = "file";
    return out;
}

struct ZipEntryMeta {
    std::string name;
    uint32_t crc = 0;
    uint32_t size = 0;
    uint32_t offset = 0;
};

bool sendZipToSocket(int sock, Gallery* gallery,
                     const std::vector<MediaFile>& files,
                     bool groupByGame,
                     const std::string& downloadName) {
    std::ostringstream header;
    header << "HTTP/1.1 200 OK\r\n";
    header << "Content-Type: application/zip\r\n";
    header << "Content-Disposition: attachment; filename=\"" << downloadName << "\"\r\n";
    header << "Cache-Control: no-store\r\n";
    header << "Access-Control-Allow-Origin: *\r\n";
    header << "Connection: close\r\n";
    header << "\r\n";
    std::string hdr = header.str();
    if (!sendAll(sock, hdr.c_str(), hdr.size())) return false;

    std::vector<ZipEntryMeta> entries;
    uint32_t offset = 0;

    time_t now = time(nullptr);
    struct tm* t = localtime(&now);
    uint16_t dosTime = 0, dosDate = 0;
    if (t) {
        dosTime = (uint16_t)((t->tm_hour << 11) | (t->tm_min << 5) | (t->tm_sec / 2));
        dosDate = (uint16_t)(((t->tm_year - 80) << 9) | ((t->tm_mon + 1) << 5) | t->tm_mday);
    }

    for (const auto& file : files) {
        std::string zipName = file.filename;
        if (groupByGame) {
            std::string folder = file.gameName.empty() ? "Misc" : file.gameName;
            zipName = sanitizeZipName(folder) + "/" + sanitizeZipName(file.filename);
        } else {
            zipName = sanitizeZipName(file.filename);
        }

        std::vector<uint8_t> local;
        put32(local, 0x04034b50);
        put16(local, 20);
        put16(local, 0x0008); // data descriptor
        put16(local, 0);      // store
        put16(local, dosTime);
        put16(local, dosDate);
        put32(local, 0);
        put32(local, 0);
        put32(local, 0);
        put16(local, (uint16_t)zipName.size());
        put16(local, 0);
        local.insert(local.end(), zipName.begin(), zipName.end());
        if (!sendAll(sock, local.data(), local.size())) return false;

        ZipEntryMeta meta;
        meta.name = zipName;
        meta.offset = offset;
        offset += (uint32_t)local.size();

        uint32_t crc = 0;
        uint32_t size = 0;
        bool ok = gallery->streamFile(file.filename, [&](const uint8_t* data, size_t n) {
            crc = crc32_update(crc, data, n);
            size += (uint32_t)n;
            return sendAll(sock, data, n);
        });
        if (!ok) return false;

        std::vector<uint8_t> desc;
        put32(desc, 0x08074b50);
        put32(desc, crc);
        put32(desc, size);
        put32(desc, size);
        if (!sendAll(sock, desc.data(), desc.size())) return false;

        meta.crc = crc;
        meta.size = size;
        offset += size + (uint32_t)desc.size();
        entries.push_back(meta);
    }

    uint32_t centralStart = offset;
    for (const auto& e : entries) {
        std::vector<uint8_t> cd;
        put32(cd, 0x02014b50);
        put16(cd, 20);
        put16(cd, 20);
        put16(cd, 0x0008);
        put16(cd, 0);
        put16(cd, dosTime);
        put16(cd, dosDate);
        put32(cd, e.crc);
        put32(cd, e.size);
        put32(cd, e.size);
        put16(cd, (uint16_t)e.name.size());
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, 0);
        put32(cd, 0);
        put32(cd, e.offset);
        cd.insert(cd.end(), e.name.begin(), e.name.end());
        if (!sendAll(sock, cd.data(), cd.size())) return false;
        offset += (uint32_t)cd.size();
    }

    uint32_t centralSize = offset - centralStart;
    std::vector<uint8_t> end;
    put32(end, 0x06054b50);
    put16(end, 0);
    put16(end, 0);
    put16(end, (uint16_t)entries.size());
    put16(end, (uint16_t)entries.size());
    put32(end, centralSize);
    put32(end, centralStart);
    put16(end, 0);
    return sendAll(sock, end.data(), end.size());
}
