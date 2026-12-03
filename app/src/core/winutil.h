#pragma once
// Internal: UTF-8 <-> UTF-16 for Win32 calls. Not for public headers.
// On Android there is nothing to convert: paths are plain UTF-8 (ASCII in
// practice), so widen/narrow become byte casts.
#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>

namespace glint {

inline std::wstring widen(const std::string& s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

inline std::string narrow(const std::wstring& s)
{
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

inline std::string env_utf8(const wchar_t* name)
{
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return std::string();
    std::wstring v((size_t)n, L'\0');
    n = GetEnvironmentVariableW(name, &v[0], n);
    v.resize(n);
    return narrow(v);
}

}

#else

#include <string>

namespace glint {

inline std::wstring widen(const std::string& s)
{
    std::wstring out;
    out.reserve(s.size());
    for (char c : s) out.push_back((unsigned char)c);
    return out;
}

inline std::string narrow(const std::wstring& s)
{
    std::string out;
    out.reserve(s.size());
    for (wchar_t c : s) out.push_back((char)(c & 0xff));
    return out;
}

}

#endif
