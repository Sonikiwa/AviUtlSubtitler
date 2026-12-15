#pragma once

#include <windows.h>
#include <filesystem>
#include <string>

namespace caption_logs {
namespace fs = std::filesystem;

inline fs::path temporary_root() {
    wchar_t path[32768]{};
    const DWORD n = GetTempPathW(32768, path);
    return n && n < 32768 ? fs::path(path) / L"AviUtlSubtitler" : fs::path{};
}

inline fs::path archive_root() {
    wchar_t path[32768]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", path, 32768);
    return n && n < 32768 ? fs::path(path) / L"AviUtlSubtitler" / L"Logs" : fs::path{};
}

inline bool local_path(const fs::path& path) {
    return path.is_absolute() && path.root_name().native().size() == 2
        && GetDriveTypeW(path.root_path().c_str()) == DRIVE_FIXED;
}

inline bool plain_path(const fs::path& path) {
    if (!local_path(path)) return false;
    auto current = path.root_path();
    for (const auto& part : path.relative_path()) {
        if (part == L"." || part == L"..") return false;
        current /= part;
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return false;
    }
    return true;
}

inline fs::path latest_caption_log(const fs::path& archive, const fs::path& temporary) {
    fs::path latest;
    fs::file_time_type newest{};
    for (const auto& root : {archive, temporary}) {
        if (root.empty() || !plain_path(root)) continue;
        std::error_code ec;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            const auto folder = it->path();
            const auto file = folder / L"captions.tsv";
            if (!plain_path(folder) || !plain_path(file)) continue;
            std::error_code attr;
            if (!fs::is_regular_file(file, attr) || !fs::file_size(file, attr) || attr) continue;
            auto time = fs::last_write_time(file, attr);
            if (!attr && (latest.empty() || time > newest)) {
                latest = folder;
                newest = time;
            }
        }
    }
    return latest;
}

inline bool publish(const fs::path& from, const fs::path& to, const fs::path& stage) {
    std::error_code ec;
    if (!fs::create_directory(stage, ec)) return false;
    const auto staging_file = stage / L"captions.tsv";
    const bool copied = CopyFileW(from.c_str(), staging_file.c_str(), TRUE);
    const bool moved = copied && MoveFileExW(staging_file.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH);
    DeleteFileW(staging_file.c_str());
    RemoveDirectoryW(stage.c_str());
    return moved;
}

inline bool archive(const fs::path& from, const fs::path& root) {
    if (!local_path(root)) return false;
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec || !plain_path(root)) return false;
    const auto folder = root / from.parent_path().filename();
    if (!fs::create_directory(folder, ec)) return false;
    return publish(from, folder / L"captions.tsv", folder / L"stage");
}

inline bool sidecar(const fs::path& from, const fs::path& media) {
    if (!plain_path(media)) return false;
    const auto stem = media.filename().native() + L".subtitler-" + from.parent_path().filename().native();
    const auto folder = media.parent_path();
    return publish(from, folder / (stem + L".tsv"), folder / (L"." + stem + L".stage"));
}
}
