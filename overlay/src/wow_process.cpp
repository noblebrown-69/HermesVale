#include "wow_process.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace fs = std::filesystem;

namespace hv {

namespace {

std::string baseLower(std::string_view name) {
    std::string s(name);
    const auto slash = s.find_last_of("/\\");
    if (slash != std::string::npos) s = s.substr(slash + 1);
    // Drop trailing NUL/newline and Wine's possible " (deleted)".
    while (!s.empty() && (s.back() == '\0' || s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

bool isWowExecutableName(std::string_view name) {
    const std::string b = baseLower(name);
    return b == "wow.exe" || b == "wowclassic.exe" || b == "wowt.exe" || b == "wowb.exe" ||
           b == "wow_classic.exe" || b == "wowclassicbeta.exe";
}

#ifndef _WIN32
namespace {

std::string readSmall(const fs::path& p, std::size_t maxBytes = 4096) {
    std::ifstream in(p, std::ios::binary);
    std::string s(maxBytes, '\0');
    in.read(s.data(), static_cast<std::streamsize>(maxBytes));
    s.resize(static_cast<std::size_t>(std::max<std::streamsize>(in.gcount(), 0)));
    return s;
}

}  // namespace
#endif

bool wowIsRunning() {
#ifdef _WIN32
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            char name[MAX_PATH * 2] = {};
            WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name, sizeof(name) - 1, nullptr, nullptr);
            if (isWowExecutableName(name)) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
#else
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator("/proc", ec)) {
        const std::string pid = entry.path().filename().string();
        if (pid.empty() || !std::isdigit(static_cast<unsigned char>(pid[0]))) continue;
        const std::string comm = readSmall(entry.path() / "comm", 64);
        if (isWowExecutableName(comm)) return true;
        // Under Proton/Wine the comm may be truncated or renamed; argv[0] holds
        // the Windows executable path, e.g. "C:\Program Files (x86)\...\Wow.exe".
        const std::string cmdline = readSmall(entry.path() / "cmdline");
        const std::string argv0 = cmdline.substr(0, cmdline.find('\0'));
        if (!argv0.empty() && isWowExecutableName(argv0)) return true;
    }
    return false;
#endif
}

}  // namespace hv
