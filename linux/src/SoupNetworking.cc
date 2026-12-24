// HTTP and WebSocket clients for ReactCxxPlatform, on libsoup 3.
//
// They back JS fetch/XMLHttpRequest and WebSocket, and the dev loop (bundle
// download, Metro's /message socket, the HMR socket).
//
// All soup work runs on one "rngtk-network" thread with its own
// GMainContext, never on the GTK main loop: DevServerHelper blocks on a
// future for the bundle, and that must not need the thread it blocks. So
// callbacks arrive on the network thread; React Native's consumers
// (NetworkingModule, WebSocketModule, PackagerConnection, DevServerHelper)
// hop to the JS thread themselves.
#include "SoupNetworking.h"

#include "BlobStore.h"

#include <glog/logging.h>
#include <libsoup/soup.h>
#include <react/http/IHttpClient.h>
#include <react/http/IWebSocketClient.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace facebook::react {

namespace {

using rngtk::BlobStore;
using rngtk::HttpRequest;
using rngtk::readLocalUri;

// ---------------------------------------------------------------------------
// The network thread

class NetworkThread {
 public:
  static NetworkThread &get() {
    // Never destroyed: requests may still be finishing during exit.
    static auto *instance = new NetworkThread();
    return *instance;
  }

  // Runs `fn` on the network thread (later, even when called from it).
  void post(std::function<void()> fn) {
    auto *data = new std::function<void()>(std::move(fn));
    GSource *source = g_idle_source_new();
    g_source_set_priority(source, G_PRIORITY_DEFAULT);
    g_source_set_callback(
        source,
        [](gpointer p) -> gboolean {
          (*static_cast<std::function<void()> *>(p))();
          return G_SOURCE_REMOVE;
        },
        data, [](gpointer p) { delete static_cast<std::function<void()> *>(p); });
    g_source_attach(source, context_);
    g_source_unref(source);
  }

  GMainContext *context() const { return context_; }
  SoupSession *session() const { return session_; }

  // Network thread only.
  SoupCookieJar *jar() const { return jar_; }
  void setJar(SoupCookieJar *jar, const std::string &path) {
    soup_session_remove_feature(session_, SOUP_SESSION_FEATURE(jar_));
    g_object_unref(jar_);
    jar_ = jar;
    jarPath_ = path;
    soup_session_add_feature(session_, SOUP_SESSION_FEATURE(jar_));
  }
  const std::string &jarPath() const { return jarPath_; }

 private:
  NetworkThread() : context_(g_main_context_new()) {
    std::mutex mutex;
    std::condition_variable ready;
    bool started = false;
    thread_ = std::thread([&] {
      g_main_context_push_thread_default(context_);
      // Created here so its async operations belong to this context.
      session_ = soup_session_new_with_options("user-agent",
                                               "react-native-gtk4", nullptr);
      // React Native applies its own per-request timeouts.
      soup_session_set_timeout(session_, 0);
      // Cookies persist between requests (in memory until setCookieStore).
      jar_ = soup_cookie_jar_new();
      soup_session_add_feature(session_, SOUP_SESSION_FEATURE(jar_));
      GMainLoop *loop = g_main_loop_new(context_, FALSE);
      {
        // Notify under the lock: the constructor's `ready` lives on its
        // stack and goes away as soon as it sees `started`.
        std::lock_guard<std::mutex> lock(mutex);
        started = true;
        ready.notify_one();
      }
      g_main_loop_run(loop);
    });
    std::unique_lock<std::mutex> lock(mutex);
    ready.wait(lock, [&] { return started; });
    thread_.detach();
  }

  GMainContext *context_;
  SoupSession *session_{nullptr};
  SoupCookieJar *jar_{nullptr};
  std::string jarPath_;
  std::thread thread_;
};

std::string errorMessage(GError *error) {
  return error && error->message ? error->message : "unknown error";
}

// ---------------------------------------------------------------------------
// HTTP

constexpr gsize kReadChunk = 64 * 1024;

// One request; lives until its last callback, touched only on the network
// thread (cancel() posts there).
struct Request : std::enable_shared_from_this<Request> {
  http::NetworkCallbacks callbacks;
  std::function<void(const std::string &)> onResponseURL;
  SoupMessage *message{nullptr};
  GCancellable *cancellable{g_cancellable_new()};
  GSource *timeoutSource{nullptr};
  GInputStream *stream{nullptr};
  std::string body;      // whole body (non-incremental)
  std::string pending;   // incremental text not yet taken by the callback
  int64_t loaded{0};
  int64_t total{-1};
  int64_t uploaded{0};
  int64_t uploadTotal{0};
  bool cancelled{false};
  bool timedOut{false};
  bool done{false};

  ~Request() {
    if (timeoutSource) {
      g_source_destroy(timeoutSource);
      g_source_unref(timeoutSource);
    }
    g_clear_object(&stream);
    g_clear_object(&message);
    g_clear_object(&cancellable);
  }

  void complete(const std::string &error) {
    if (done) return;
    done = true;
    if (timeoutSource) g_source_destroy(timeoutSource);
    // A cancelled request reports nothing: its owner has moved on.
    if (cancelled) return;
    if (callbacks.onResponseComplete) {
      // XMLHttpRequest only looks at the timeout flag when there is an
      // error message ("timeout", OkHttp's on Android).
      callbacks.onResponseComplete(timedOut ? "timeout" : error, timedOut);
    }
  }

  void respond(uint16_t status, http::Headers headers, const std::string &url) {
    if (cancelled) return;
    if (onResponseURL) onResponseURL(url);
    if (callbacks.onResponse) callbacks.onResponse(status, std::move(headers));
  }
};

// The request travels through GIO callbacks as a heap shared_ptr.
using RequestRef = std::shared_ptr<Request>;

void readNext(RequestRef request);

void onRead(GObject *source, GAsyncResult *result, gpointer data) {
  RequestRef request = std::move(*static_cast<RequestRef *>(data));
  delete static_cast<RequestRef *>(data);
  GError *error = nullptr;
  GBytes *bytes =
      g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), result, &error);
  if (!bytes) {
    request->complete(errorMessage(error));
    g_clear_error(&error);
    return;
  }
  gsize size = 0;
  auto *chunk = static_cast<const char *>(g_bytes_get_data(bytes, &size));
  auto &cb = request->callbacks;
  bool incremental = cb.sendIncrementalUpdates && cb.onBodyIncremental;
  if (size > 0 && !request->cancelled) {
    request->loaded += size;
    if (incremental) {
      request->pending.append(chunk, size);
      // The callback returns how many bytes it took; the rest is offered
      // again with the next chunk. (The Linux Networking module takes
      // everything and keeps a split UTF-8 sequence itself.)
      int64_t taken = cb.onBodyIncremental(
          request->loaded, request->total,
          folly::IOBuf::copyBuffer(request->pending));
      request->pending.erase(
          0, std::min<size_t>(std::max<int64_t>(taken, 0),
                              request->pending.size()));
    } else {
      request->body.append(chunk, size);
    }
    if (cb.sendProgressUpdates && cb.onBodyProgress) {
      cb.onBodyProgress(request->loaded, request->total);
    }
  }
  g_bytes_unref(bytes);
  if (size > 0) {
    readNext(std::move(request));
    return;
  }
  // End of body. Incremental bytes the callback never took go out once
  // more, so none are lost.
  if (!request->cancelled && incremental && !request->pending.empty()) {
    cb.onBodyIncremental(request->loaded, request->total,
                         folly::IOBuf::copyBuffer(request->pending));
    request->pending.clear();
  }
  if (!request->cancelled && cb.onBody && !incremental) {
    cb.onBody(folly::IOBuf::copyBuffer(request->body));
  }
  request->complete("");
}

void readNext(RequestRef request) {
  GInputStream *stream = request->stream;
  GCancellable *cancellable = request->cancellable;
  g_input_stream_read_bytes_async(stream, kReadChunk, G_PRIORITY_DEFAULT,
                                  cancellable, onRead,
                                  new RequestRef(std::move(request)));
}

void onSent(GObject *source, GAsyncResult *result, gpointer data) {
  RequestRef request = std::move(*static_cast<RequestRef *>(data));
  delete static_cast<RequestRef *>(data);
  GError *error = nullptr;
  request->stream =
      soup_session_send_finish(SOUP_SESSION(source), result, &error);
  if (!request->stream) {
    request->complete(errorMessage(error));
    g_clear_error(&error);
    return;
  }
  SoupMessageHeaders *responseHeaders =
      soup_message_get_response_headers(request->message);
  request->total = soup_message_headers_get_content_length(responseHeaders);
  if (request->total == 0 &&
      soup_message_headers_get_encoding(responseHeaders) !=
          SOUP_ENCODING_CONTENT_LENGTH) {
    request->total = -1;
  }
  // libsoup decodes gzip/deflate/br bodies, so Content-Length (the encoded
  // size) isn't the number of bytes we read: report the total as unknown,
  // as OkHttp does on Android.
  const char *encoding =
      soup_message_headers_get_one(responseHeaders, "Content-Encoding");
  if (encoding && g_ascii_strcasecmp(encoding, "identity") != 0) {
    request->total = -1;
  }
  http::Headers headers;
  SoupMessageHeadersIter iter;
  soup_message_headers_iter_init(&iter, responseHeaders);
  const char *name;
  const char *value;
  while (soup_message_headers_iter_next(&iter, &name, &value)) {
    headers.emplace_back(name, value);
  }
  // The URL after redirects (fetch's Response.url, XHR's responseURL).
  gchar *url = g_uri_to_string(soup_message_get_uri(request->message));
  request->respond(
      static_cast<uint16_t>(soup_message_get_status(request->message)),
      std::move(headers), url ? url : "");
  g_free(url);
  readNext(std::move(request));
}

std::string headerValue(const http::Headers &headers, const char *name) {
  for (const auto &[k, v] : headers) {
    if (g_ascii_strcasecmp(k.c_str(), name) == 0) return v;
  }
  return "";
}

// Fills the request body; returns an error message, or "" on success.
std::string setBody(SoupMessage *message, const http::Headers &headers,
                    const http::Body &body, int64_t *size) {
  std::string contentType = headerValue(headers, "Content-Type");
  const char *type = contentType.empty() ? nullptr : contentType.c_str();
  auto setBytes = [&](GBytes *bytes, const char *defaultType) {
    *size = g_bytes_get_size(bytes);
    soup_message_set_request_body_from_bytes(message, type ? type : defaultType,
                                             bytes);
    g_bytes_unref(bytes);
  };
  if (body.string) {
    // XMLHttpRequest's send(string) default.
    setBytes(g_bytes_new(body.string->data(), body.string->size()),
             "text/plain;charset=UTF-8");
  } else if (body.base64) {
    gsize len = 0;
    guchar *data = g_base64_decode(body.base64->c_str(), &len);
    setBytes(g_bytes_new_take(data, len), nullptr);
  } else if (body.formData) {
    SoupMultipart *multipart = soup_multipart_new(SOUP_FORM_MIME_TYPE_MULTIPART);
    for (const auto &field : *body.formData) {
      std::string data;
      if (field.string) {
        data = *field.string;
      } else if (field.uri) {
        auto contents = readLocalUri(*field.uri);
        if (!contents) {
          soup_multipart_free(multipart);
          return "Could not read form data file " + *field.uri;
        }
        data = std::move(*contents);
      }
      SoupMessageHeaders *partHeaders =
          soup_message_headers_new(SOUP_MESSAGE_HEADERS_MULTIPART);
      bool hasDisposition = false;
      for (const auto &[k, v] : field.headers) {
        soup_message_headers_append(partHeaders, k.c_str(), v.c_str());
        hasDisposition |=
            g_ascii_strcasecmp(k.c_str(), "Content-Disposition") == 0;
      }
      if (!hasDisposition) {
        std::string disposition = "form-data; name=\"" + field.fieldName + "\"";
        soup_message_headers_append(partHeaders, "Content-Disposition",
                                    disposition.c_str());
      }
      GBytes *bytes = g_bytes_new(data.data(), data.size());
      soup_multipart_append_part(multipart, partHeaders, bytes);
      g_bytes_unref(bytes);
      soup_message_headers_unref(partHeaders);
    }
    GBytes *bytes = nullptr;
    soup_multipart_to_message(multipart, soup_message_get_request_headers(message),
                              &bytes);
    soup_multipart_free(multipart);
    *size = g_bytes_get_size(bytes);
    // The multipart boundary is in the Content-Type set above.
    soup_message_set_request_body_from_bytes(message, nullptr, bytes);
    g_bytes_unref(bytes);
  } else if (body.blob) {
    // The Networking module resolves Blob bodies to `string`; a blob id
    // alone (another IHttpClient caller) is sent whole.
    auto data = BlobStore::get().resolve(*body.blob);
    if (!data) return "Blob " + *body.blob + " is not available";
    std::string blobType = BlobStore::get().type(*body.blob);
    setBytes(g_bytes_new(data->data(), data->size()),
             blobType.empty() ? nullptr : blobType.c_str());
  }
  return "";
}

// "starting" runs before each send (and resend after a redirect), after
// the cookie jar's handler, which replaces a Cookie header the app set
// (or removes it when the jar has none): put the app's back in front.
void mergeAppCookies(SoupMessage *message, gpointer data) {
  auto *appCookies = static_cast<std::string *>(data);
  SoupMessageHeaders *headers = soup_message_get_request_headers(message);
  const char *jar = soup_message_headers_get_one(headers, "Cookie");
  std::string value = *appCookies;
  if (jar && *jar && value != jar) value += std::string("; ") + jar;
  soup_message_headers_replace(headers, "Cookie", value.c_str());
}

bool isLocalScheme(const char *scheme) {
  return scheme && (g_ascii_strcasecmp(scheme, "data") == 0 ||
                    g_ascii_strcasecmp(scheme, "blob") == 0 ||
                    g_ascii_strcasecmp(scheme, "file") == 0);
}

class SoupRequestToken : public http::IRequestToken {
 public:
  explicit SoupRequestToken(std::weak_ptr<Request> request)
      : request_(std::move(request)) {}

  // Dropping the token does not cancel: DevServerHelper discards it.
  void cancel() noexcept override {
    NetworkThread::get().post([weak = request_] {
      if (auto request = weak.lock()) {
        request->cancelled = true;
        g_cancellable_cancel(request->cancellable);
      }
    });
  }

 private:
  std::weak_ptr<Request> request_;
};

// data:, blob: and file: URLs: read here, then delivered through the same
// stream reads as an http body.
void startLocal(const RequestRef &request, const HttpRequest &options,
                const char *scheme) {
  if (g_ascii_strcasecmp(options.method.c_str(), "GET") != 0) {
    request->complete("Method " + options.method + " is not supported for " +
                      scheme + ": URLs");
    return;
  }
  std::string type;
  std::optional<std::string> data;
  if (g_ascii_strcasecmp(scheme, "data") == 0) {
    char *contentType = nullptr;
    if (GBytes *bytes = soup_uri_decode_data_uri(options.url.c_str(), &contentType)) {
      gsize len = 0;
      auto *p = static_cast<const char *>(g_bytes_get_data(bytes, &len));
      data = std::string(p ? p : "", len);
      g_bytes_unref(bytes);
    }
    type = contentType ? contentType : "text/plain;charset=US-ASCII";
    g_free(contentType);
  } else if (g_ascii_strcasecmp(scheme, "blob") == 0) {
    data = BlobStore::get().resolveURL(options.url, &type);
  } else {
    data = readLocalUri(options.url);
    if (data) {
      gchar *path = g_filename_from_uri(options.url.c_str(), nullptr, nullptr);
      gboolean uncertain = FALSE;
      gchar *guess = g_content_type_guess(
          path, reinterpret_cast<const guchar *>(data->data()),
          std::min<size_t>(data->size(), 4096), &uncertain);
      gchar *mime = guess ? g_content_type_get_mime_type(guess) : nullptr;
      if (mime) type = mime;
      g_free(mime);
      g_free(guess);
      g_free(path);
    }
  }
  if (!data) {
    request->complete("Could not load " + options.url);
    return;
  }
  request->total = static_cast<int64_t>(data->size());
  http::Headers headers;
  if (!type.empty()) headers.emplace_back("Content-Type", type);
  headers.emplace_back("Content-Length", std::to_string(data->size()));
  request->respond(200, std::move(headers), options.url);
  auto *holder = new std::string(std::move(*data));
  GBytes *bytes = g_bytes_new_with_free_func(
      holder->data(), holder->size(),
      [](gpointer p) { delete static_cast<std::string *>(p); }, holder);
  request->stream = g_memory_input_stream_new_from_bytes(bytes);
  g_bytes_unref(bytes);
  readNext(request);
}

void startRequest(const RequestRef &request, const HttpRequest &options) {
  if (request->cancelled) return;
  char *scheme = g_uri_parse_scheme(options.url.c_str());
  if (isLocalScheme(scheme)) {
    startLocal(request, options, scheme);
    g_free(scheme);
    return;
  }
  g_free(scheme);
  request->message = soup_message_new(options.method.c_str(), options.url.c_str());
  if (!request->message) {
    request->complete("Invalid URL: " + options.url);
    return;
  }
  SoupMessageHeaders *requestHeaders =
      soup_message_get_request_headers(request->message);
  std::string appCookies;
  for (const auto &[name, value] : options.headers) {
    if (options.withCredentials && g_ascii_strcasecmp(name.c_str(), "Cookie") == 0) {
      appCookies += (appCookies.empty() ? "" : "; ") + value;
      continue;
    }
    soup_message_headers_append(requestHeaders, name.c_str(), value.c_str());
  }
  if (!options.withCredentials) {
    // No cookies sent or stored (XMLHttpRequest withCredentials = false,
    // fetch credentials: 'omit').
    soup_message_disable_feature(request->message, SOUP_TYPE_COOKIE_JAR);
  }
  // GET and HEAD requests have no body (XMLHttpRequest send()).
  bool bodyless = g_ascii_strcasecmp(options.method.c_str(), "GET") == 0 ||
                  g_ascii_strcasecmp(options.method.c_str(), "HEAD") == 0;
  if (!bodyless && options.rawBody) {
    std::string type = headerValue(options.headers, "Content-Type");
    request->uploadTotal = static_cast<int64_t>(options.rawBody->size());
    GBytes *bytes = g_bytes_new(options.rawBody->data(), options.rawBody->size());
    soup_message_set_request_body_from_bytes(
        request->message, type.empty() ? nullptr : type.c_str(), bytes);
    g_bytes_unref(bytes);
  } else if (!bodyless) {
    std::string error = setBody(request->message, options.headers, options.body,
                                &request->uploadTotal);
    if (!error.empty()) {
      request->complete(error);
      return;
    }
  }
  if (request->callbacks.onUploadProgress && request->uploadTotal > 0) {
    g_signal_connect_data(
        request->message, "wrote-body-data",
        G_CALLBACK(+[](SoupMessage *, guint chunk, gpointer data) {
          auto *weak = static_cast<std::weak_ptr<Request> *>(data);
          if (auto r = weak->lock(); r && !r->cancelled) {
            r->uploaded += chunk;
            r->callbacks.onUploadProgress(r->uploaded, r->uploadTotal);
          }
        }),
        new std::weak_ptr<Request>(request),
        +[](gpointer data, GClosure *) {
          delete static_cast<std::weak_ptr<Request> *>(data);
        },
        GConnectFlags(0));
  }
  if (options.timeout > 0) {
    request->timeoutSource = g_timeout_source_new(options.timeout);
    g_source_set_callback(
        request->timeoutSource,
        [](gpointer data) -> gboolean {
          auto *weak = static_cast<std::weak_ptr<Request> *>(data);
          if (auto r = weak->lock(); r && !r->done) {
            r->timedOut = true;
            g_cancellable_cancel(r->cancellable);
          }
          return G_SOURCE_REMOVE;
        },
        new std::weak_ptr<Request>(request),
        [](gpointer data) {
          delete static_cast<std::weak_ptr<Request> *>(data);
        });
    g_source_attach(request->timeoutSource, NetworkThread::get().context());
  }
  soup_session_send_async(NetworkThread::get().session(), request->message,
                          G_PRIORITY_DEFAULT, request->cancellable, onSent,
                          new RequestRef(request));
  // Connected after send_async queued the message, so it runs after the
  // cookie jar's "starting" handler.
  if (!appCookies.empty()) {
    g_signal_connect_data(
        request->message, "starting", G_CALLBACK(mergeAppCookies),
        new std::string(std::move(appCookies)),
        +[](gpointer data, GClosure *) { delete static_cast<std::string *>(data); },
        GConnectFlags(0));
  }
}

class SoupHttpClient : public IHttpClient {
 public:
  std::unique_ptr<http::IRequestToken> sendRequest(
      http::NetworkCallbacks &&callbacks, const std::string &method,
      const std::string &url, const http::Headers &headers,
      const http::Body &body, uint32_t timeout,
      std::optional<std::string> /*loggingId*/) override {
    return rngtk::sendHttpRequest(
        std::move(callbacks),
        rngtk::HttpRequest{.method = method,
                           .url = url,
                           .headers = headers,
                           .body = body,
                           .timeout = timeout});
  }
};

// ---------------------------------------------------------------------------
// WebSocket

class SoupWebSocketClient : public IWebSocketClient {
 public:
  SoupWebSocketClient() : impl_(std::make_shared<Impl>()) {}

  ~SoupWebSocketClient() override {
    {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      impl_->onClosed = nullptr;
      impl_->onMessage = nullptr;
      impl_->onConnect = nullptr;
    }
    // Hand our reference over: if this one outlived the post, ~Impl (and
    // its g_object_unref of the connection) would run on this thread.
    NetworkThread::get().post(
        [impl = std::move(impl_)] { impl->shutdown("destroyed"); });
  }

  void setOnClosedCallback(OnClosedCallback &&callback) noexcept override {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->onClosed = std::move(callback);
  }

  void setOnMessageCallback(OnMessageCallback &&callback) noexcept override {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->onMessage = std::move(callback);
  }

  void connect(const std::string &url, OnConnectCallback &&callback) override {
    {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      impl_->onConnect = std::move(callback);
    }
    NetworkThread::get().post([impl = impl_, url] { impl->connect(url); });
  }

  void close(const std::string &reason) override {
    NetworkThread::get().post([impl = impl_, reason] { impl->shutdown(reason); });
  }

  void send(const std::string &message) override {
    NetworkThread::get().post([impl = impl_, message] { impl->send(message); });
  }

  void ping() override {
    // libsoup has no single-ping call; keepalive pings serve the same purpose.
    NetworkThread::get().post([impl = impl_] {
      if (impl->connection) {
        soup_websocket_connection_set_keepalive_interval(impl->connection, 15);
      }
    });
  }

 private:
  struct Impl : std::enable_shared_from_this<Impl> {
    std::mutex mutex;  // guards the callbacks
    OnConnectCallback onConnect;
    OnClosedCallback onClosed;
    OnMessageCallback onMessage;

    // Network thread only.
    SoupWebsocketConnection *connection{nullptr};
    GCancellable *cancellable{nullptr};
    std::deque<std::string> outbox;  // sent before the socket opened
    bool closing{false};

    ~Impl() {
      if (connection) {
        g_signal_handlers_disconnect_by_data(connection, this);
        g_object_unref(connection);
      }
      g_clear_object(&cancellable);
    }

    void connect(const std::string &url) {
      // libsoup takes http(s) URLs for the WebSocket handshake.
      std::string httpUrl = url;
      if (httpUrl.rfind("ws://", 0) == 0) httpUrl = "http://" + httpUrl.substr(5);
      if (httpUrl.rfind("wss://", 0) == 0) httpUrl = "https://" + httpUrl.substr(6);
      SoupMessage *message = soup_message_new(SOUP_METHOD_GET, httpUrl.c_str());
      if (!message) {
        connected(false, "Invalid URL: " + url);
        return;
      }
      cancellable = g_cancellable_new();
      soup_session_websocket_connect_async(
          NetworkThread::get().session(), message, nullptr, nullptr,
          G_PRIORITY_DEFAULT, cancellable, onConnected,
          new std::shared_ptr<Impl>(shared_from_this()));
      g_object_unref(message);
    }

    static void onConnected(GObject *source, GAsyncResult *result,
                            gpointer data) {
      auto self = std::move(*static_cast<std::shared_ptr<Impl> *>(data));
      delete static_cast<std::shared_ptr<Impl> *>(data);
      GError *error = nullptr;
      SoupWebsocketConnection *connection =
          soup_session_websocket_connect_finish(SOUP_SESSION(source), result,
                                                &error);
      if (!connection) {
        self->connected(false, errorMessage(error));
        g_clear_error(&error);
        return;
      }
      if (self->closing) {
        soup_websocket_connection_close(connection, SOUP_WEBSOCKET_CLOSE_NORMAL,
                                        nullptr);
        g_object_unref(connection);
        return;
      }
      self->connection = connection;
      // HMR updates and LogBox symbolication payloads exceed soup's 128 KiB
      // default.
      soup_websocket_connection_set_max_incoming_payload_size(connection, 0);
      g_signal_connect(connection, "message", G_CALLBACK(onMessageSignal),
                       self.get());
      g_signal_connect(connection, "closed", G_CALLBACK(onClosedSignal),
                       self.get());
      self->connected(true, "");
      while (!self->outbox.empty()) {
        self->send(self->outbox.front());
        self->outbox.pop_front();
      }
    }

    void connected(bool ok, const std::string &error) {
      OnConnectCallback cb;
      {
        std::lock_guard<std::mutex> lock(mutex);
        cb = onConnect;
      }
      if (cb) cb(ok, error);
    }

    static void onMessageSignal(SoupWebsocketConnection *, gint /*type*/,
                                GBytes *message, gpointer data) {
      auto *self = static_cast<Impl *>(data);
      gsize size = 0;
      auto *bytes = static_cast<const char *>(g_bytes_get_data(message, &size));
      OnMessageCallback cb;
      {
        std::lock_guard<std::mutex> lock(self->mutex);
        cb = self->onMessage;
      }
      if (cb) cb(std::string(bytes ? bytes : "", size));
    }

    static void onClosedSignal(SoupWebsocketConnection *connection,
                               gpointer data) {
      auto *self = static_cast<Impl *>(data);
      const char *reason = soup_websocket_connection_get_close_data(connection);
      OnClosedCallback cb;
      {
        std::lock_guard<std::mutex> lock(self->mutex);
        cb = self->onClosed;
      }
      if (cb) cb(reason ? reason : "");
    }

    void send(const std::string &message) {
      if (!connection) {
        if (!closing) outbox.push_back(message);
        return;
      }
      if (soup_websocket_connection_get_state(connection) !=
          SOUP_WEBSOCKET_STATE_OPEN) {
        return;
      }
      // Messages are text frames; send_text needs a NUL-terminated string.
      soup_websocket_connection_send_text(connection, message.c_str());
    }

    void shutdown(const std::string &reason) {
      closing = true;
      outbox.clear();
      if (cancellable) g_cancellable_cancel(cancellable);
      if (connection && soup_websocket_connection_get_state(connection) ==
                            SOUP_WEBSOCKET_STATE_OPEN) {
        soup_websocket_connection_close(connection, SOUP_WEBSOCKET_CLOSE_NORMAL,
                                        reason.c_str());
      }
    }
  };

  std::shared_ptr<Impl> impl_;
};

}  // namespace

HttpClientFactory getHttpClientFactory() {
  return []() { return std::make_unique<SoupHttpClient>(); };
}

WebSocketClientFactory getWebSocketClientFactory() {
  return []() { return std::make_unique<SoupWebSocketClient>(); };
}

}  // namespace facebook::react

namespace rngtk {

using namespace facebook::react;

std::unique_ptr<http::IRequestToken> sendHttpRequest(
    http::NetworkCallbacks &&callbacks, HttpRequest options,
    std::function<void(const std::string &url)> onResponseURL) {
  auto request = std::make_shared<Request>();
  request->callbacks = std::move(callbacks);
  request->onResponseURL = std::move(onResponseURL);
  std::weak_ptr<Request> weak = request;
  // The posted job holds the only strong reference. A Request must die on
  // the network thread: ~Request unrefs the response stream, which closes
  // it, and libsoup finishes the message (asserting it is on the context
  // that queued it) right there. Kept here too, a request that finished
  // before this function returned would die on the caller's thread.
  NetworkThread::get().post(
      [request = std::move(request), options = std::move(options)] {
        startRequest(request, options);
      });
  return std::make_unique<SoupRequestToken>(std::move(weak));
}

void setCookieStore(const std::string &path) {
  NetworkThread::get().post([path] {
    auto &thread = NetworkThread::get();
    if (path == thread.jarPath()) return;
    SoupCookieJar *jar = nullptr;
    if (!path.empty()) {
      gchar *dir = g_path_get_dirname(path.c_str());
      if (g_mkdir_with_parents(dir, 0700) != 0) {
        LOG(WARNING) << "Cookies: can't create " << dir << ", keeping them in memory";
      } else {
        jar = soup_cookie_jar_db_new(path.c_str(), FALSE);
      }
      g_free(dir);
    }
    if (!jar) jar = soup_cookie_jar_new();
    // Session cookies set before now carry over (a DB jar only loads the
    // ones with an expiry date from disk).
    GSList *cookies = soup_cookie_jar_all_cookies(thread.jar());
    for (GSList *l = cookies; l; l = l->next) {
      auto *cookie = static_cast<SoupCookie *>(l->data);
      if (!soup_cookie_get_expires(cookie)) {
        soup_cookie_jar_add_cookie(jar, cookie);  // takes it
        l->data = nullptr;
      }
    }
    g_slist_free_full(cookies, [](gpointer c) {
      if (c) soup_cookie_free(static_cast<SoupCookie *>(c));
    });
    thread.setJar(jar, path);
  });
}

void clearCookies(std::function<void(bool hadCookies)> done) {
  NetworkThread::get().post([done = std::move(done)] {
    SoupCookieJar *jar = NetworkThread::get().jar();
    GSList *cookies = soup_cookie_jar_all_cookies(jar);
    bool had = cookies != nullptr;
    for (GSList *l = cookies; l; l = l->next) {
      soup_cookie_jar_delete_cookie(jar, static_cast<SoupCookie *>(l->data));
    }
    g_slist_free_full(cookies, reinterpret_cast<GDestroyNotify>(soup_cookie_free));
    if (done) done(had);
  });
}

std::optional<std::string> readLocalUri(const std::string &uri) {
  char *scheme = g_uri_parse_scheme(uri.c_str());
  std::string kind = scheme ? scheme : "";
  g_free(scheme);
  if (g_ascii_strcasecmp(kind.c_str(), "blob") == 0) {
    return BlobStore::get().resolveURL(uri);
  }
  if (g_ascii_strcasecmp(kind.c_str(), "data") == 0) {
    GBytes *bytes = soup_uri_decode_data_uri(uri.c_str(), nullptr);
    if (!bytes) return std::nullopt;
    gsize len = 0;
    auto *p = static_cast<const char *>(g_bytes_get_data(bytes, &len));
    std::string data(p ? p : "", len);
    g_bytes_unref(bytes);
    return data;
  }
  std::string file;
  if (g_ascii_strcasecmp(kind.c_str(), "file") == 0) {
    gchar *path = g_filename_from_uri(uri.c_str(), nullptr, nullptr);
    if (!path) return std::nullopt;
    file = path;
    g_free(path);
  } else if (kind.empty()) {
    file = uri;  // a plain path
  } else {
    return std::nullopt;
  }
  gchar *contents = nullptr;
  gsize length = 0;
  if (!g_file_get_contents(file.c_str(), &contents, &length, nullptr)) {
    return std::nullopt;
  }
  std::string data(contents, length);
  g_free(contents);
  return data;
}

}  // namespace rngtk
