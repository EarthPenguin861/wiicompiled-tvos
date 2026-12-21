#pragma once

// A game server on the local network (configured with [remote] url in Config.toml) that holds
// the disc files the device does not keep, and a copy of the game's saves.
//
// Disc files: at DVD start-up the server's file list is merged into the disc index, so a file
// that is missing locally is read from the server instead. Reads go through a small in-memory
// chunk cache with read-ahead, so sequential readers (movies, streamed music) rarely wait on
// the network.
//
// Saves: when the game starts and a save the server has is missing locally (tvOS can delete an
// app's Caches folder to make room), it is downloaded before the game reads it. While the game
// runs, saves that changed and then stayed unchanged for a few seconds are uploaded; the server
// keeps earlier versions.
//
// Protocol (HTTP/1.1, plain text on the local network, X-Wii-Token header on every request):
//   GET  /g/<game>/manifest          "<size>\t<path>\n" per disc file, paths relative to files/
//   GET  /g/<game>/data/<path>       a disc file; honours "Range: bytes=a-b"
//   GET  /g/<game>/save-index        "<size>\t<fnv1a64 hex>\t<path>\n" per save file
//   GET  /g/<game>/save/<path>       a save file
//   PUT  /g/<game>/save/<path>       store a save file (the server keeps the previous version)
//   GET  /g/<game>/mod-manifest      "<size>\t<disc path>\t<source>\n" per file the enabled mods
//                                    replace or add (the server resolves Riivolution packs)
//   GET  /g/<game>/mod-data/<source> a mod file; honours "Range: bytes=a-b"
//   GET  /g/<game>/mods              the Mods menu (settings_overlay.cpp parses it)
//   POST /g/<game>/mods?id=..&..     change a mod; POST /g/<game>/upload-server?on=1|0 opens or
//                                    closes the server's temporary upload page

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace RemoteStore {

// Disc files that live on the server are indexed under host paths that start with this prefix,
// followed by the file's path relative to the disc's files/ directory.
inline constexpr const char* kHostPrefix = "wiicompiled-remote:";
// After kHostPrefix: a mod file rather than a disc file.
inline constexpr const char* kModKeyPrefix = "mod:";

struct ModFileEntry {
    std::string discPath; // relative to files/, forward slashes
    std::string source;   // the server's name for the file, for mod-data/
    uint64_t size = 0;
};

struct ManifestEntry {
    std::string path; // relative to files/, forward slashes
    uint64_t size = 0;
};

// Whether a server is configured.
bool Enabled();

// The configured server, for messages ("http://host:port").
std::string ServerText();

// The disc files the server has for this game ("RMCP"). False with a reason when it cannot be
// reached.
bool FetchManifest(const std::string& gameCode, std::vector<ManifestEntry>& entries, std::string& error);

// Downloads the disc's sys/ files (fst.bin, boot.bin, ...) into <dvdRoot>/sys and creates
// <dvdRoot>/files, for a device whose local copy tvOS deleted along with Library/Caches. True when
// <dvdRoot>/sys/fst.bin exists afterwards. (Protocol: GET /g/<game>/sys-manifest lists
// "<size>\t<path>" lines; GET /g/<game>/sys/<path> returns a file.)
bool FetchSystemFiles(const std::string& gameCode, const std::filesystem::path& dvdRoot, std::string& error);

// The files the enabled mods replace or add, in no particular order (the server already merged
// them). True with no entries when no mod is on or the server predates mods.
bool FetchModManifest(const std::string& gameCode, std::vector<ModFileEntry>& entries, std::string& error);
std::filesystem::path MakeRemoteModHostPath(const std::string& source);
// The fnv1a64 (hex) of the mod manifest the game started with, "" when it was not fetched. The Mods
// menu compares it with the server's current one to know whether a restart would change anything.
std::string ModRevisionAtStart();

// One request for the Mods menu ("mods", "mods?id=x&enabled=1", "upload-server?on=1"): the
// reply's text, or false with the server's error text. Blocks; call it off the render thread.
// Only works after the disc's file list came from the server.
bool ModsRequest(const char* method, const std::string& what, std::string& reply, std::string& error);

bool IsRemoteHostPath(const std::filesystem::path& hostPath);
std::filesystem::path MakeRemoteHostPath(const std::string& relativePath);

// Reads exactly `length` bytes at `offset` of a server disc file into `destination`. Retries for
// a while before giving up, because the game cannot continue without the data.
bool ReadDiscRange(const std::filesystem::path& hostPath, uint64_t offset, uint32_t length,
                   std::vector<uint8_t>& destination, std::string& error);

// Restores saves missing under <nandRoot>/<scope> from the server, then keeps uploading changes
// from a background thread. Call once, before the game opens its save.
void StartSaveSync(const std::filesystem::path& nandRoot, const std::string& gameCode);

} // namespace RemoteStore
