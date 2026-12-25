#pragma once
#include "gallery.hpp"
#include <string>
#include <vector>

// Stream a ZIP (store, no compression) of the given files to a socket.
// If groupByGame is true, entries are stored as "Game Name/filename".
bool sendZipToSocket(int sock, Gallery* gallery,
                     const std::vector<MediaFile>& files,
                     bool groupByGame,
                     const std::string& downloadName);
