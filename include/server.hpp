#pragma once
#include <atomic>
#include <string>
#include <vector>
#include <pthread.h>
#include "gallery.hpp"
#include "auth.hpp"

struct ClientRequest {
    std::string method;
    std::string path;
    std::string query;
    std::string body;
    std::string pin;
    long rangeStart = -1;
    long rangeEnd   = -1;
};

class Server {
public:
    Server(int port, Gallery* gallery, Auth* auth);
    ~Server();

    void start();
    void stop();
    void requestRestart();
    bool isRunning() const { return m_running.load(); }

private:
    static const int MAX_CLIENTS = 4;

    int m_port;
    int m_socket;
    Gallery* m_gallery;
    Auth* m_auth;
    std::atomic<bool> m_running;
    std::atomic<bool> m_restartRequested;
    std::atomic<int> m_activeClients;
    pthread_t m_thread;
    bool m_threadStarted;

    static void* threadFunc(void* arg);
    static void* clientThread(void* arg);
    void serverLoop();
    bool openListeningSocket();
    void closeListeningSocket();
    bool isNetworkAvailable() const;
    void handleClient(int clientSock);
    bool readRequest(int sock, std::string& raw);

    // Request parsing
    ClientRequest parseRequest(const std::string& raw);
    std::string getQueryParam(const std::string& query, const std::string& key) const;

    // Response builders
    void sendResponse(int sock, int code, const std::string& contentType,
                      const std::string& body);
    void sendFile(int sock, const std::string& filepath, const std::string& contentType,
                  long rangeStart = -1, long rangeEnd = -1);
    void sendNotFound(int sock);
    void sendForbidden(int sock, const std::string& message);

    // Route handlers
    void handleIndex(int sock);
    void handleAPI(int sock, const ClientRequest& req);
    void handleMedia(int sock, const ClientRequest& req);
    void handleThumb(int sock, const ClientRequest& req);
    void handleZip(int sock, const ClientRequest& req);
    void handleDelete(int sock, const ClientRequest& req);

    std::vector<std::string> parseFilenameList(const ClientRequest& req) const;
    void parseListFilters(const ClientRequest& req, std::string& filter, std::string& game,
                          std::string& storage, int& year, int& month) const;

    // Helpers
    std::string urlDecode(const std::string& s) const;
    std::string guessMime(const std::string& filename);
};
