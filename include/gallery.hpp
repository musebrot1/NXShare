#pragma once
#include <string>
#include <vector>
#include <mutex>
#include <map>
#include <functional>
#include <switch.h>

enum MediaType {
    MEDIA_SCREENSHOT,
    MEDIA_VIDEO,
    MEDIA_UNKNOWN
};

struct MediaFile {
    std::string filename;
    std::string fullPath;
    std::string date;
    std::string time;
    std::string gameId;
    std::string gameName;   // Resolved from NS application control data
    std::string storage;    // "system" (NAND) or "sd"
    s64 sortTimestamp;      // UTC epoch seconds used for cross-format ordering
    MediaType type;
    size_t filesize;
    CapsAlbumEntry capsEntry;
};

class Gallery {
public:
    Gallery();
    ~Gallery();

    void scan();
    bool albumChanged();
    int getCount() const;
    int getGeneration() const;
    int getScreenshotCount() const;
    int getVideoCount() const;
    const std::vector<MediaFile>& getFiles() const;
    bool copyByFilename(const std::string& filename, MediaFile& out) const;
    std::vector<MediaFile> copyMatching(const std::string& filter,
                                        const std::string& game, int year, int month,
                                        const std::string& storage) const;
    std::vector<std::string> listFilenames(const std::string& filter,
                                           const std::string& game, int year, int month,
                                           const std::string& storage) const;
    std::string toJSON(int offset = 0, int limit = 50, const std::string& filter = "",
                       const std::string& game = "", int year = 0, int month = 0,
                       const std::string& storage = "") const;
    std::vector<std::string> getGameNames() const;

    // Get JPEG thumbnail via capsa API (works for both screenshots and videos)
    bool getThumbnail(const std::string& filename, std::vector<uint8_t>& outJpeg) const;

    // Serve file content to a socket directly (screenshots via capsa, videos via stream)
    bool serveFileToSocket(const std::string& filename, int sock, long rangeStart, long rangeEnd) const;

    // Stream raw file bytes (used by zip downloads)
    bool streamFile(const std::string& filename,
                    const std::function<bool(const uint8_t*, size_t)>& sink) const;

    bool deleteFile(const std::string& filename);

private:
    mutable std::mutex m_mutex;
    mutable std::mutex m_capsaMutex;
    mutable std::mutex m_nameMutex;
    mutable std::mutex m_scanMutex;
    std::vector<MediaFile> m_files;
    std::map<std::string, std::string> m_gameNameCache;
    std::string m_albumRoot;
    int m_generation = 0;
    u64 m_lastSdCount = 0;
    u64 m_lastNandCount = 0;
    int m_lastPngCount = 0;
    mutable bool m_capsaReady = false;

    void ensureCapsa() const;
    void detectAlbumRoot();
    int countPngFiles() const;
    void scanStorage(CapsAlbumStorage storage, std::vector<MediaFile>& out);
    void parseFilename(MediaFile& file) const;
    void resolveGameNames(std::vector<MediaFile>& files);
    void scanPngDirectory(const char* dirPath, std::vector<MediaFile>& out);
    int countPngDirectory(const char* dirPath) const;
    const MediaFile* findByFilenameUnlocked(const std::string& filename) const;
    int screenshotCountUnlocked() const;
    int videoCountUnlocked() const;
    std::vector<std::string> gameNamesUnlocked() const;
    bool matchesFilter(const MediaFile& f, const std::string& filter,
                       const std::string& game, int year, int month,
                       const std::string& storage) const;
    static std::string jsonEscape(const std::string& s);
};
