#pragma once
#include <string>
#include <vector>
#include <mutex>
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

    void scan();
    int getCount() const;
    int getGeneration() const;
    int getScreenshotCount() const;
    int getVideoCount() const;
    const std::vector<MediaFile>& getFiles() const;
    bool copyByFilename(const std::string& filename, MediaFile& out) const;
    std::string toJSON(int offset = 0, int limit = 50, const std::string& filter = "",
                       const std::string& game = "", int year = 0, int month = 0,
                       const std::string& storage = "") const;
    std::vector<std::string> getGameNames() const;

    // Get JPEG thumbnail via capsa API (works for both screenshots and videos)
    bool getThumbnail(const std::string& filename, std::vector<uint8_t>& outJpeg) const;

    // Serve file content to a socket directly (screenshots via capsa, videos via stream)
    bool serveFileToSocket(const std::string& filename, int sock, long rangeStart, long rangeEnd) const;

private:
    mutable std::mutex m_mutex;
    mutable std::mutex m_capsaMutex;
    std::vector<MediaFile> m_files;
    int m_generation = 0;

    void scanStorage(CapsAlbumStorage storage, std::vector<MediaFile>& out);
    void parseFilename(MediaFile& file) const;
    void resolveGameNames(std::vector<MediaFile>& files);
    void scanPngDirectory(const char* dirPath, std::vector<MediaFile>& out);
    const MediaFile* findByFilenameUnlocked(const std::string& filename) const;
    int screenshotCountUnlocked() const;
    int videoCountUnlocked() const;
    std::vector<std::string> gameNamesUnlocked() const;
    static std::string jsonEscape(const std::string& s);
};
