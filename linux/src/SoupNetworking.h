// The Linux side of SoupNetworking.cc, beyond ReactCxxPlatform's
// IHttpClient: what the Networking module (LinuxNetworking.cc) needs for
// XMLHttpRequest and fetch.
#pragma once

#include <react/http/IHttpClient.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace rngtk {

struct HttpRequest {
  std::string method;
  std::string url;
  facebook::react::http::Headers headers;
  // string, base64 or formData (FormData parts' uri may be file:, data: or
  // blob:). GET and HEAD send no body.
  facebook::react::http::Body body;
  // Or the body's bytes as they are (a Blob, a file); Content-Type only
  // from `headers`.
  std::optional<std::string> rawBody;
  uint32_t timeout = 0;  // ms, 0 for none
  // Send the cookie jar's cookies and store the response's Set-Cookie.
  bool withCredentials = true;
};

// Sends `request`. http(s) goes through libsoup (redirects followed, the
// cookie jar applied); data:, blob: and file: URLs (GET only) answer
// locally with status 200. onResponseURL, if set, gets the URL after
// redirects just before callbacks.onResponse. Callbacks arrive on the
// network thread.
std::unique_ptr<facebook::react::http::IRequestToken> sendHttpRequest(
    facebook::react::http::NetworkCallbacks &&callbacks, HttpRequest request,
    std::function<void(const std::string &url)> onResponseURL = nullptr);

// Keeps cookies in the SQLite database at `path` (Mozilla's format;
// cookies with an expiry date persist, session cookies stay in memory).
// Until it is called (and with ""), cookies live in memory only.
void setCookieStore(const std::string &path);

// Deletes every cookie; `done` (on the network thread) gets whether there
// were any.
void clearCookies(std::function<void(bool hadCookies)> done);

// The bytes of a file: URL or path, a data: URL or a blob: URL.
std::optional<std::string> readLocalUri(const std::string &uri);

}  // namespace rngtk
