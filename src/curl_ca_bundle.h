#pragma once

#include <filesystem>
#include <initializer_list>
#include <string>
#include <system_error>

// Where this system keeps the certificates HTTPS is checked against. libcurl
// remembers the place it had on the machine it was built on, which for the
// libcurl inside our AppImage is Debian's: other distributions keep the file
// elsewhere, and every HTTPS request failed there.

inline constexpr std::initializer_list<const char*> kCaBundles = {
    "/etc/ssl/certs/ca-certificates.crt",  // Debian, Ubuntu, Arch, Alpine
    "/etc/pki/tls/certs/ca-bundle.crt",    // Fedora, RHEL
    "/etc/ssl/ca-bundle.pem",              // openSUSE
    "/etc/ssl/cert.pem",                   // macOS, the BSDs
};

// The file to give libcurl, or "" to leave its own choice alone: it has no
// built-in file, the file is there, or none of `candidates` is.
inline std::string ca_bundle_override(
    const char* built_in,
    std::initializer_list<const char*> candidates = kCaBundles) {
  std::error_code ec;
  if (built_in == nullptr || std::filesystem::exists(built_in, ec)) return {};
  for (const char* path : candidates) {
    if (std::filesystem::exists(path, ec)) return path;
  }
  return {};
}

#ifdef HAS_LIBCURL
#include <curl/curl.h>

inline void curl_use_system_ca_bundle(CURL* curl) {
#if LIBCURL_VERSION_NUM >= 0x074600  // 7.70.0 tells its built-in path
  const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
  if (info->age < CURLVERSION_SEVENTH) return;
  const std::string bundle = ca_bundle_override(info->cainfo);
  // libcurl copies the string.
  if (!bundle.empty()) {
    curl_easy_setopt(curl, CURLOPT_CAINFO, bundle.c_str());
  }
#endif
}
#endif
