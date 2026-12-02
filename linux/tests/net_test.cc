// SoupNetworking against a local libsoup server, no Metro needed:
//
//   rngtk-net-test
//
// Cookies (kept between requests, persisted in the SQLite store across a
// reload, not sent or stored without credentials, an app's Cookie header
// kept, clearCookies), the URL after redirects, request bodies (GET sends
// none, the default text Content-Type, raw bytes), data:, blob: and file:
// URLs, and Authorization dropped on a redirect to another host.
#include "../src/BlobStore.h"
#include "../src/SoupNetworking.h"

#include <glib/gstdio.h>
#include <libsoup/soup.h>

#include <chrono>
#include <cstdio>
#include <future>
#include <string>
#include <thread>

using namespace facebook::react;

namespace {

int failures = 0;

void check(bool ok, const std::string &what) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) failures++;
}

struct Result {
  int status = 0;
  std::string url;
  std::string contentType;
  std::string body;
  std::string error;
};

Result fetch(const std::string &url, rngtk::HttpRequest request = {}) {
  if (request.method.empty()) request.method = "GET";
  request.url = url;
  auto result = std::make_shared<Result>();
  auto done = std::make_shared<std::promise<void>>();
  http::NetworkCallbacks callbacks{
      .onResponse =
          [result](uint16_t status, const http::Headers &headers) {
            result->status = status;
            for (const auto &[k, v] : headers) {
              if (g_ascii_strcasecmp(k.c_str(), "Content-Type") == 0) result->contentType = v;
            }
          },
      .onBody =
          [result](std::unique_ptr<folly::IOBuf> buf) {
            result->body = buf->moveToFbString().toStdString();
          },
      .onResponseComplete =
          [result, done](const std::string &error, bool) {
            result->error = error;
            done->set_value();
          },
  };
  rngtk::sendHttpRequest(std::move(callbacks), std::move(request),
                         [result](const std::string &u) { result->url = u; });
  auto future = done->get_future();
  if (future.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
    result->error = "no completion within 15 s";
  }
  return *result;
}

std::string text(const char *s) { return s ? s : ""; }

// The server runs on a thread of its own: fetch() blocks this one.
std::string startServer() {
  std::promise<std::string> base;
  std::thread([&base] {
    GMainContext *context = g_main_context_new();
    g_main_context_push_thread_default(context);
    SoupServer *server = soup_server_new(nullptr, nullptr);
    soup_server_add_handler(
        server, nullptr,
        [](SoupServer *, SoupServerMessage *msg, const char *path, GHashTable *, gpointer) {
          SoupMessageHeaders *in = soup_server_message_get_request_headers(msg);
          SoupMessageHeaders *out = soup_server_message_get_response_headers(msg);
          std::string p = path, body;
          int status = 200;
          if (p == "/set-cookie") {
            soup_message_headers_append(out, "Set-Cookie", "keep=1; Max-Age=3600; Path=/");
            soup_message_headers_append(out, "Set-Cookie", "session=2; Path=/");
          } else if (p == "/set-other") {
            soup_message_headers_append(out, "Set-Cookie", "other=3; Max-Age=3600; Path=/");
          } else if (p == "/cookie") {
            body = text(soup_message_headers_get_one(in, "Cookie"));
          } else if (p == "/auth") {
            body = text(soup_message_headers_get_one(in, "Authorization"));
          } else if (p == "/redirect") {
            status = 302;
            soup_message_headers_append(out, "Location", "/final");
          } else if (p == "/final") {
            body = "final";
          } else if (p == "/echo") {
            GBytes *bytes = soup_message_body_flatten(soup_server_message_get_request_body(msg));
            gsize len = 0;
            auto *data = static_cast<const char *>(g_bytes_get_data(bytes, &len));
            body = text(soup_message_headers_get_one(in, "Content-Type")) + "|" +
                   std::string(data ? data : "", len);
            g_bytes_unref(bytes);
          } else {
            status = 404;
          }
          // /other-host/...: a redirect to the same server under another
          // host name (localhost vs 127.0.0.1).
          if (p == "/to-other-host") {
            GUri *uri = soup_server_message_get_uri(msg);
            std::string target = "http://localhost:" + std::to_string(g_uri_get_port(uri)) + "/auth";
            status = 302;
            soup_message_headers_append(out, "Location", target.c_str());
          }
          soup_server_message_set_status(msg, status, nullptr);
          soup_server_message_set_response(msg, "text/plain", SOUP_MEMORY_COPY, body.data(),
                                           body.size());
        },
        nullptr, nullptr);
    GError *error = nullptr;
    if (!soup_server_listen_local(server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error)) {
      base.set_value("");
      return;
    }
    GSList *uris = soup_server_get_uris(server);
    GUri *uri = static_cast<GUri *>(uris->data);
    base.set_value("http://127.0.0.1:" + std::to_string(g_uri_get_port(uri)));
    g_slist_free_full(uris, reinterpret_cast<GDestroyNotify>(g_uri_unref));
    GMainLoop *loop = g_main_loop_new(context, FALSE);
    g_main_loop_run(loop);
  }).detach();
  return base.get_future().get();
}

bool contains(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

bool clearCookies() {
  std::promise<bool> had;
  rngtk::clearCookies([&had](bool h) { had.set_value(h); });
  return had.get_future().get();
}

}  // namespace

int main() {
  std::string base = startServer();
  if (base.empty()) {
    printf("FAIL could not start the server\n");
    return 1;
  }
  gchar *dir = g_dir_make_tmp("rngtk-net-test-XXXXXX", nullptr);
  std::string db = std::string(dir) + "/cookies/cookies.sqlite";
  rngtk::setCookieStore(db);

  // Cookies
  fetch(base + "/set-cookie");
  Result r = fetch(base + "/cookie");
  check(contains(r.body, "keep=1") && contains(r.body, "session=2"),
        "cookies are sent on later requests (" + r.body + ")");

  rngtk::HttpRequest omit;
  omit.withCredentials = false;
  r = fetch(base + "/cookie", omit);
  check(r.body.empty(), "withCredentials=false sends no cookies (" + r.body + ")");
  fetch(base + "/set-other", omit);
  r = fetch(base + "/cookie");
  check(!contains(r.body, "other=3"), "withCredentials=false stores no cookies (" + r.body + ")");

  rngtk::HttpRequest app;
  app.headers = {{"Cookie", "mine=1"}};
  r = fetch(base + "/cookie", app);
  check(contains(r.body, "mine=1") && contains(r.body, "keep=1"),
        "an app's Cookie header is kept beside the jar's (" + r.body + ")");

  // Persisted: a memory-only jar doesn't have the dated cookie, the
  // database read back does.
  rngtk::setCookieStore("");
  r = fetch(base + "/cookie");
  check(!contains(r.body, "keep=1") && contains(r.body, "session=2"),
        "switching stores keeps session cookies only (" + r.body + ")");
  rngtk::setCookieStore(db);
  r = fetch(base + "/cookie");
  check(contains(r.body, "keep=1"), "dated cookies persist in the database (" + r.body + ")");

  check(clearCookies(), "clearCookies reports there were cookies");
  r = fetch(base + "/cookie");
  check(r.body.empty(), "clearCookies deletes them (" + r.body + ")");
  rngtk::setCookieStore("");
  rngtk::setCookieStore(db);
  r = fetch(base + "/cookie");
  check(r.body.empty(), "...from the database too (" + r.body + ")");
  check(!clearCookies(), "clearCookies with none reports false");

  // Redirects
  r = fetch(base + "/redirect");
  check(r.status == 200 && r.body == "final" && r.url == base + "/final",
        "the response URL is the one after redirects (" + r.url + ")");
  rngtk::HttpRequest auth;
  auth.headers = {{"Authorization", "Bearer secret"}};
  r = fetch(base + "/auth", auth);
  check(r.body == "Bearer secret", "Authorization is sent (" + r.body + ")");
  r = fetch(base + "/to-other-host", auth);
  check(r.status == 200 && r.body.empty(),
        "Authorization is dropped on a redirect to another host (" + r.body + ")");

  // Bodies
  rngtk::HttpRequest get;
  get.body.string = "ignored";
  r = fetch(base + "/echo", get);
  check(r.body == "|", "GET sends no body (" + r.body + ")");
  rngtk::HttpRequest post;
  post.method = "POST";
  post.body.string = "hi";
  r = fetch(base + "/echo", post);
  check(r.body == "text/plain;charset=UTF-8|hi",
        "a string body defaults to text/plain;charset=UTF-8 (" + r.body + ")");
  rngtk::HttpRequest raw;
  raw.method = "POST";
  raw.rawBody = std::string("\x00\x01\xFF", 3);
  r = fetch(base + "/echo", raw);
  check(r.body == std::string("|\x00\x01\xFF", 4), "a raw body is sent as is, no Content-Type");

  // Local URLs
  r = fetch("data:text/plain;charset=utf-8,h%C3%A9llo");
  check(r.status == 200 && r.body == "h\xC3\xA9llo" && contains(r.contentType, "text/plain"),
        "data: URL (" + r.body + ", " + r.contentType + ")");
  std::string blobId = rngtk::BlobStore::get().store("abcdef", "text/x-blob");
  r = fetch("blob:" + blobId + "?offset=1&size=3");
  check(r.status == 200 && r.body == "bcd" && r.contentType == "text/x-blob",
        "blob: URL with offset and size (" + r.body + ")");
  r = fetch("blob:no-such-blob");
  check(!r.error.empty(), "a released blob: URL is an error (" + r.error + ")");
  std::string file = std::string(dir) + "/hello.txt";
  g_file_set_contents(file.c_str(), "file body", -1, nullptr);
  gchar *fileUrl = g_filename_to_uri(file.c_str(), nullptr, nullptr);
  r = fetch(fileUrl);
  check(r.status == 200 && r.body == "file body" && r.url == fileUrl,
        "file: URL (" + r.body + ", " + r.contentType + ")");
  g_free(fileUrl);
  rngtk::HttpRequest put;
  put.method = "PUT";
  r = fetch("data:,x", put);
  check(!r.error.empty(), "only GET for local URLs (" + r.error + ")");

  g_remove(file.c_str());
  g_remove(db.c_str());
  g_rmdir((std::string(dir) + "/cookies").c_str());
  g_rmdir(dir);
  g_free(dir);
  return failures ? 1 : 0;
}
