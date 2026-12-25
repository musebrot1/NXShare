#include "server.hpp"
#include "gallery.hpp"
#include "zip.hpp"
#include <switch.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sstream>
#include <algorithm>
#include <vector>

// Embedded web frontend - include directly so no linker symbol needed
#include "html_data.cpp"  // lives in include/
#include "thumb.hpp"
#include "png_placeholder.hpp"

struct ClientJob {
    Server* server;
    int sock;
};

Server::Server(int port, Gallery* gallery, Auth* auth)
    : m_port(port), m_socket(-1), m_gallery(gallery), m_auth(auth),
      m_running(false), m_restartRequested(false), m_activeClients(0),
      m_thread(), m_threadStarted(false) {}

Server::~Server() {
    stop();
}

void Server::start() {
    if (m_threadStarted) return;

    m_running.store(true);
    m_restartRequested.store(false);
    if (pthread_create(&m_thread, nullptr, threadFunc, this) != 0) {
        m_running.store(false);
        return;
    }
    m_threadStarted = true;
}

void Server::stop() {
    if (!m_threadStarted) return;

    m_running.store(false);
    m_restartRequested.store(true);
    pthread_join(m_thread, nullptr);
    m_threadStarted = false;

    while (m_activeClients.load() > 0)
        svcSleepThread(20000000ULL);
}

void Server::requestRestart() {
    m_restartRequested.store(true);
}

void* Server::threadFunc(void* arg) {
    ((Server*)arg)->serverLoop();
    return nullptr;
}

void* Server::clientThread(void* arg) {
    ClientJob* job = static_cast<ClientJob*>(arg);
    job->server->handleClient(job->sock);
    shutdown(job->sock, SHUT_RDWR);
    close(job->sock);
    job->server->m_activeClients.fetch_sub(1);
    delete job;
    return nullptr;
}

bool Server::isNetworkAvailable() const {
    NifmInternetConnectionStatus status{};
    NifmInternetConnectionType type{};
    u32 strength = 0;
    Result rc = nifmGetInternetConnectionStatus(&type, &strength, &status);
    return R_SUCCEEDED(rc) && status == NifmInternetConnectionStatus_Connected;
}

bool Server::openListeningSocket() {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return false;

    // Allow address reuse
    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(m_port);

    if (bind(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(sock);
        return false;
    }

    if (listen(sock, 16) < 0) {
        close(sock);
        return false;
    }

    m_socket = sock;
    return true;
}

void Server::closeListeningSocket() {
    if (m_socket < 0) return;
    shutdown(m_socket, SHUT_RDWR);
    close(m_socket);
    m_socket = -1;
}

void Server::serverLoop() {
    while (m_running.load()) {
        if (m_restartRequested.exchange(false))
            closeListeningSocket();

        if (m_socket < 0) {
            if (!isNetworkAvailable() || !openListeningSocket()) {
                svcSleepThread(500000000ULL);
                continue;
            }
        }

        // Use select() with timeout so we can check m_running
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(m_socket, &fds);
        struct timeval tv = {1, 0}; // 1 second timeout

        int ready = select(m_socket + 1, &fds, nullptr, nullptr, &tv);
        if (ready == 0) {
            if (!isNetworkAvailable())
                closeListeningSocket();
            continue;
        }
        if (ready < 0) {
            if (errno != EINTR) {
                closeListeningSocket();
                svcSleepThread(250000000ULL);
            }
            continue;
        }
        if (!FD_ISSET(m_socket, &fds)) continue;

        struct sockaddr_in clientAddr;
        socklen_t clientLen = sizeof(clientAddr);
        int clientSock = accept(m_socket, (struct sockaddr*)&clientAddr, &clientLen);
        if (clientSock < 0) {
            if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                closeListeningSocket();
                svcSleepThread(250000000ULL);
            }
            continue;
        }

        if (m_activeClients.load() >= MAX_CLIENTS) {
            handleClient(clientSock);
            shutdown(clientSock, SHUT_RDWR);
            close(clientSock);
            continue;
        }

        ClientJob* job = new ClientJob{this, clientSock};
        m_activeClients.fetch_add(1);
        pthread_t client;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&client, &attr, clientThread, job) != 0) {
            m_activeClients.fetch_sub(1);
            handleClient(clientSock);
            shutdown(clientSock, SHUT_RDWR);
            close(clientSock);
            delete job;
        }
        pthread_attr_destroy(&attr);
    }

    closeListeningSocket();
}

bool Server::readRequest(int sock, std::string& raw) {
    raw.clear();
    char buf[4096];
    while (raw.find("\r\n\r\n") == std::string::npos) {
        int received = recv(sock, buf, sizeof(buf), 0);
        if (received <= 0) return false;
        raw.append(buf, received);
        if (raw.size() > 65536) return false;
    }

    size_t headerEnd = raw.find("\r\n\r\n") + 4;
    int contentLength = 0;
    std::istringstream headers(raw.substr(0, headerEnd));
    std::string line;
    while (std::getline(headers, line)) {
        if (line.size() >= 15 && (line.find("Content-Length:") == 0 || line.find("content-length:") == 0)) {
            contentLength = atoi(line.c_str() + 15);
            break;
        }
    }
    if (contentLength < 0) contentLength = 0;
    if (contentLength > 65536) return false;

    while ((int)(raw.size() - headerEnd) < contentLength) {
        int received = recv(sock, buf, sizeof(buf), 0);
        if (received <= 0) return false;
        raw.append(buf, received);
    }
    return true;
}

void Server::handleClient(int clientSock) {
    // Time out hung request reads. Leave send blocking so large zips and videos can finish.
    struct timeval recvTv = {5, 0};
    setsockopt(clientSock, SOL_SOCKET, SO_RCVTIMEO, &recvTv, sizeof(recvTv));

    std::string raw;
    if (!readRequest(clientSock, raw)) return;
    ClientRequest req = parseRequest(raw);

    // Route
    if (req.path == "/" || req.path == "/index.html") {
        handleIndex(clientSock);
    } else if (req.path.substr(0, 4) == "/api") {
        handleAPI(clientSock, req);
    } else if (req.path.substr(0, 7) == "/media/") {
        handleMedia(clientSock, req);
    } else if (req.path.substr(0, 7) == "/thumb/") {
        handleThumb(clientSock, req);
    } else if (req.path == "/icon.jpg") {
        FILE* f = fopen("romfs:/icon.jpg", "rb");
        if (!f) f = fopen("sdmc:/switch/NXShare/icon.jpg", "rb");
        if (!f) f = fopen("sdmc:/switch/icon.jpg", "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            std::vector<uint8_t> buf(sz);
            fread(buf.data(), 1, sz, f);
            fclose(f);
            std::string body(buf.begin(), buf.end());
            sendResponse(clientSock, 200, "image/jpeg", body);
        } else {
            sendNotFound(clientSock);
        }
    } else {
        sendNotFound(clientSock);
    }
}

ClientRequest Server::parseRequest(const std::string& raw) {
    ClientRequest req;
    req.rangeStart = -1;
    req.rangeEnd   = -1;
    std::istringstream stream(raw);
    std::string line;
    std::getline(stream, line);

    // Parse "GET /path?query HTTP/1.1"
    size_t sp1 = line.find(' ');
    size_t sp2 = line.rfind(' ');
    if (sp1 == std::string::npos || sp2 == std::string::npos || sp1 == sp2) {
        req.method = "GET";
        req.path   = "/";
        return req;
    }

    req.method = line.substr(0, sp1);
    std::string pathQuery = line.substr(sp1 + 1, sp2 - sp1 - 1);

    size_t qmark = pathQuery.find('?');
    if (qmark != std::string::npos) {
        req.path  = pathQuery.substr(0, qmark);
        req.query = pathQuery.substr(qmark + 1);
    } else {
        req.path = pathQuery;
    }

    int contentLength = 0;
    while (std::getline(stream, line)) {
        if (line.empty() || line == "\r") break;
        if (line.find("Range:") == 0 || line.find("range:") == 0) {
            // Range: bytes=START-END
            size_t eq = line.find('=');
            size_t dash = line.find('-', eq);
            if (eq != std::string::npos && dash != std::string::npos) {
                std::string startStr = line.substr(eq+1, dash-eq-1);
                std::string endStr   = line.substr(dash+1);
                // trim whitespace/cr
                while (!startStr.empty() && (startStr.back()==' '||startStr.back()=='\r')) startStr.pop_back();
                while (!endStr.empty()   && (endStr.back()==' '  ||endStr.back()=='\r'))   endStr.pop_back();
                if (!startStr.empty()) req.rangeStart = atoll(startStr.c_str());
                if (!endStr.empty())   req.rangeEnd   = atoll(endStr.c_str());
            }
        } else if (line.find("Content-Length:") == 0 || line.find("content-length:") == 0) {
            contentLength = atoi(line.c_str() + 15);
        } else if (line.find("X-NXShare-Pin:") == 0 || line.find("x-nxshare-pin:") == 0) {
            req.pin = line.substr(14);
            while (!req.pin.empty() && (req.pin[0] == ' ' || req.pin[0] == '\t'))
                req.pin.erase(req.pin.begin());
            while (!req.pin.empty() && (req.pin.back() == '\r' || req.pin.back() == ' '))
                req.pin.pop_back();
        }
    }

    size_t headerEnd = raw.find("\r\n\r\n");
    if (headerEnd != std::string::npos && contentLength > 0) {
        size_t bodyStart = headerEnd + 4;
        if (bodyStart < raw.size())
            req.body = raw.substr(bodyStart, (size_t)contentLength);
    }

    if (req.pin.empty())
        req.pin = getQueryParam(req.query, "pin");
    return req;
}

std::string Server::getQueryParam(const std::string& query, const std::string& key) const {
    std::string search = key + "=";
    size_t pos = query.find(search);
    if (pos == std::string::npos) return "";
    pos += search.size();
    size_t end = query.find('&', pos);
    if (end == std::string::npos) end = query.size();
    return urlDecode(query.substr(pos, end - pos));
}

std::string Server::urlDecode(const std::string& s) const {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') {
            out += ' ';
        } else if (s[i] == '%' && i + 2 < s.size()) {
            int val;
            sscanf(s.c_str() + i + 1, "%02x", &val);
            out += (char)val;
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

void Server::handleIndex(int sock) {
    // Serve embedded HTML
    const char* start = _binary_data_web_index_html_start;
    size_t size = strlen(start);

    std::ostringstream header;
    header << "HTTP/1.1 200 OK\r\n";
    header << "Content-Type: text/html; charset=utf-8\r\n";
    header << "Content-Length: " << size << "\r\n";
    header << "Connection: close\r\n";
    header << "\r\n";

    std::string hdr = header.str();
    send(sock, hdr.c_str(), hdr.size(), 0);
    send(sock, start, size, 0);
}

void Server::parseListFilters(const ClientRequest& req, std::string& filter, std::string& game,
                              std::string& storage, int& year, int& month) const {
    filter = getQueryParam(req.query, "filter");
    game = getQueryParam(req.query, "game");
    storage = getQueryParam(req.query, "storage");
    year = 0;
    month = 0;
    std::string yearStr = getQueryParam(req.query, "year");
    std::string monthStr = getQueryParam(req.query, "month");
    if (!yearStr.empty()) year = atoi(yearStr.c_str());
    if (!monthStr.empty()) month = atoi(monthStr.c_str());
}

std::vector<std::string> Server::parseFilenameList(const ClientRequest& req) const {
    std::vector<std::string> names;
    std::string src = req.body;
    if (src.empty()) src = getQueryParam(req.query, "files");
    std::string current;
    for (char c : src) {
        if (c == '\n' || c == '\r' || c == ',' || c == '|') {
            if (!current.empty()) {
                names.push_back(urlDecode(current));
                current.clear();
            }
        } else {
            current += c;
        }
    }
    if (!current.empty()) names.push_back(urlDecode(current));
    return names;
}

void Server::handleAPI(int sock, const ClientRequest& req) {
    // /api/list?offset=0&limit=50&filter=screenshots|videos|""&game=...&year=...&month=...&storage=system|sd
    if (req.path == "/api/list") {
        int offset = 0, limit = 50, year = 0, month = 0;
        std::string filter, game, storage;
        parseListFilters(req, filter, game, storage, year, month);
        std::string offsetStr = getQueryParam(req.query, "offset");
        std::string limitStr  = getQueryParam(req.query, "limit");
        if (!offsetStr.empty()) offset = atoi(offsetStr.c_str());
        if (!limitStr.empty())  limit  = atoi(limitStr.c_str());
        if (limit < 0) limit = 0;
        if (limit > 100000) limit = 100000;

        std::string json = m_gallery->toJSON(offset, limit, filter, game, year, month, storage);
        sendResponse(sock, 200, "application/json; charset=utf-8", json);
        return;
    }

    if (req.path == "/api/status") {
        std::ostringstream json;
        json << "{\"count\":" << m_gallery->getCount()
             << ",\"generation\":" << m_gallery->getGeneration()
             << ",\"screenshots\":" << m_gallery->getScreenshotCount()
             << ",\"videos\":" << m_gallery->getVideoCount()
             << ",\"deleteEnabled\":" << (m_auth && m_auth->deleteEnabled() ? "true" : "false")
             << "}";
        sendResponse(sock, 200, "application/json; charset=utf-8", json.str());
        return;
    }

    if (req.path == "/api/filenames") {
        int year = 0, month = 0;
        std::string filter, game, storage;
        parseListFilters(req, filter, game, storage, year, month);
        auto names = m_gallery->listFilenames(filter, game, year, month, storage);
        std::ostringstream json;
        json << "{\"files\":[";
        for (size_t i = 0; i < names.size(); i++) {
            if (i) json << ",";
            json << "\"" << names[i] << "\"";
        }
        json << "]}";
        sendResponse(sock, 200, "application/json; charset=utf-8", json.str());
        return;
    }

    // /api/refresh - rescan gallery
    if (req.path == "/api/refresh") {
        m_gallery->scan();
        std::ostringstream json;
        json << "{\"count\":" << m_gallery->getCount()
             << ",\"generation\":" << m_gallery->getGeneration() << "}";
        sendResponse(sock, 200, "application/json; charset=utf-8", json.str());
        return;
    }

    if (req.path == "/api/zip") {
        handleZip(sock, req);
        return;
    }

    if (req.path == "/api/delete") {
        handleDelete(sock, req);
        return;
    }

    sendNotFound(sock);
}

void Server::handleZip(int sock, const ClientRequest& req) {
    std::vector<MediaFile> files;
    auto names = parseFilenameList(req);
    if (!names.empty()) {
        for (const auto& name : names) {
            if (name.find("..") != std::string::npos) continue;
            MediaFile file;
            if (m_gallery->copyByFilename(name, file))
                files.push_back(file);
        }
    } else {
        int year = 0, month = 0;
        std::string filter, game, storage;
        parseListFilters(req, filter, game, storage, year, month);
        files = m_gallery->copyMatching(filter, game, year, month, storage);
    }

    if (files.empty()) {
        sendNotFound(sock);
        return;
    }

    bool groupByGame = getQueryParam(req.query, "folders") != "0";
    std::string downloadName = "NXShare.zip";
    std::string game = getQueryParam(req.query, "game");
    if (!game.empty()) downloadName = "NXShare-game.zip";
    sendZipToSocket(sock, m_gallery, files, groupByGame, downloadName);
}

void Server::handleDelete(int sock, const ClientRequest& req) {
    if (!m_auth || !m_auth->deleteEnabled()) {
        sendForbidden(sock, "Delete requires a PIN set on the Switch");
        return;
    }
    if (!m_auth->checkPin(req.pin)) {
        sendForbidden(sock, "PIN required");
        return;
    }

    auto names = parseFilenameList(req);
    int deleted = 0;
    for (const auto& name : names) {
        if (name.find("..") != std::string::npos) continue;
        if (m_gallery->deleteFile(name)) deleted++;
    }
    if (deleted > 0) m_gallery->scan();

    std::ostringstream json;
    json << "{\"deleted\":" << deleted << ",\"count\":" << m_gallery->getCount()
         << ",\"generation\":" << m_gallery->getGeneration() << "}";
    sendResponse(sock, 200, "application/json; charset=utf-8", json.str());
}

void Server::handleMedia(int sock, const ClientRequest& req) {
    // /media/<filename>
    std::string filename = req.path.substr(7); // strip "/media/"
    filename = urlDecode(filename);

    // Security: reject paths with ".."
    if (filename.find("..") != std::string::npos) {
        sendNotFound(sock);
        return;
    }

    MediaFile file;
    if (!m_gallery->copyByFilename(filename, file)) {
        sendNotFound(sock);
        return;
    }

    if (!m_gallery->serveFileToSocket(filename, sock, req.rangeStart, req.rangeEnd)) {
        sendNotFound(sock);
    }
}


static std::string getMimeType(const std::string& path) {
    size_t dot = path.rfind('.');
    if (dot != std::string::npos) {
        std::string ext = path.substr(dot);
        if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
        if (ext == ".png")  return "image/png";
        if (ext == ".mp4")  return "video/mp4";
    }
    return "application/octet-stream";
}

void Server::handleThumb(int sock, const ClientRequest& req) {
    std::string filename = req.path.substr(7);
    filename = urlDecode(filename);
    if (filename.find("..") != std::string::npos) { sendNotFound(sock); return; }

    MediaFile file;
    if (!m_gallery->copyByFilename(filename, file)) { sendNotFound(sock); return; }

    // PNG files have no capsa entry — serve the actual PNG file as thumbnail
    // The browser scales it down via CSS; lazy loading keeps performance acceptable
    {
        const std::string& fp = file.fullPath;
        std::string ext4 = fp.size() > 4 ? fp.substr(fp.size()-4) : "";
        std::transform(ext4.begin(), ext4.end(), ext4.begin(), ::tolower);
        if (file.gameId == "png" || ext4 == ".png") {
            FILE* f = fopen(fp.c_str(), "rb");
            if (f) {
                fseek(f, 0, SEEK_END);
                long sz = ftell(f);
                fseek(f, 0, SEEK_SET);
                char hdr[256];
                int hdrLen = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\n"
                    "Content-Length: %ld\r\nAccess-Control-Allow-Origin: *\r\n"
                    "Connection: close\r\n\r\n", sz);
                send(sock, hdr, hdrLen, 0);
                char buf[4096];
                size_t n;
                while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
                    send(sock, buf, n, 0);
                fclose(f);
            }
            return;
        }
    }

    // Use capsaLoadAlbumFileThumbnail - works for both screenshots AND videos
    std::vector<uint8_t> thumb;
    if (m_gallery->getThumbnail(filename, thumb)) {
        char hdr[256];
        int hdrLen = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n"
            "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
            thumb.size());
        send(sock, hdr, hdrLen, 0);
        send(sock, (const char*)thumb.data(), thumb.size(), 0);
        return;
    }

    sendFile(sock, file.fullPath, getMimeType(file.fullPath));
}

void Server::sendResponse(int sock, int code, const std::string& contentType,
                          const std::string& body) {
    const char* reason = (code == 200) ? "OK" : (code == 403) ? "Forbidden" : (code == 404) ? "Not Found" : "OK";
    std::ostringstream header;
    header << "HTTP/1.1 " << code << " " << reason << "\r\n";
    header << "Content-Type: " << contentType << "\r\n";
    header << "Content-Length: " << body.size() << "\r\n";
    header << "Cache-Control: no-store\r\n";
    header << "Access-Control-Allow-Origin: *\r\n";
    header << "Access-Control-Allow-Headers: X-NXShare-Pin, Content-Type\r\n";
    header << "Connection: close\r\n";
    header << "\r\n";

    std::string hdr = header.str();
    send(sock, hdr.c_str(), hdr.size(), 0);
    send(sock, body.c_str(), body.size(), 0);
}

void Server::sendFile(int sock, const std::string& filepath,
                      const std::string& contentType,
                      long rangeStart, long rangeEnd) {
    FILE* f = fopen(filepath.c_str(), "rb");
    if (!f) { sendNotFound(sock); return; }

    fseek(f, 0, SEEK_END);
    long fileSize = ftell(f);
    fseek(f, 0, SEEK_SET);

    bool isRange = (rangeStart >= 0);
    if (isRange) {
        if (rangeEnd < 0 || rangeEnd >= fileSize) rangeEnd = fileSize - 1;
        long sendLen = rangeEnd - rangeStart + 1;
        char hdr[512];
        int hdrLen = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 206 Partial Content\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %ld\r\n"
            "Content-Range: bytes %ld-%ld/%ld\r\n"
            "Accept-Ranges: bytes\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Connection: close\r\n\r\n",
            contentType.c_str(), sendLen, rangeStart, rangeEnd, fileSize);
        send(sock, hdr, hdrLen, 0);
        fseek(f, rangeStart, SEEK_SET);
        long remaining = sendLen;
        char chunk[32768];
        while (remaining > 0) {
            int toRead = (int)std::min((long)sizeof(chunk), remaining);
            int rd = (int)fread(chunk, 1, toRead, f);
            if (rd <= 0) break;
            size_t sent = 0;
            while ((long)sent < rd) {
                ssize_t r = send(sock, chunk+sent, rd-sent, 0);
                if (r <= 0) { fclose(f); return; }
                sent += r;
            }
            remaining -= rd;
        }
    } else {
        char hdr[512];
        int hdrLen = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %ld\r\n"
            "Accept-Ranges: bytes\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Connection: close\r\n\r\n",
            contentType.c_str(), fileSize);
        send(sock, hdr, hdrLen, 0);
        char chunk[32768];
        size_t bytesRead;
        while ((bytesRead = fread(chunk, 1, sizeof(chunk), f)) > 0) {
            size_t sent = 0;
            while (sent < bytesRead) {
                ssize_t r = send(sock, chunk+sent, bytesRead-sent, 0);
                if (r <= 0) { fclose(f); return; }
                sent += r;
            }
        }
    }
    fclose(f);
}

void Server::sendNotFound(int sock) {
    sendResponse(sock, 404, "text/plain", "404 Not Found");
}

void Server::sendForbidden(int sock, const std::string& message) {
    sendResponse(sock, 403, "text/plain", message);
}

std::string Server::guessMime(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);

    if (lower.size() >= 4) {
        std::string ext = lower.substr(lower.size() - 4);
        if (ext == ".jpg") return "image/jpeg";
        if (ext == ".png") return "image/png";
        if (ext == ".mp4") return "video/mp4";
    }
    if (lower.size() >= 5) {
        std::string ext = lower.substr(lower.size() - 5);
        if (ext == ".jpeg") return "image/jpeg";
    }
    return "application/octet-stream";
}
