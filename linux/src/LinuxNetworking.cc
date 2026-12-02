// Networking, BlobModule and FileReaderModule (LinuxNetworking.h).
//
// The request bookkeeping (Requests) follows ReactCxxPlatform's
// NetworkingModule.cpp (Copyright (c) Meta Platforms, Inc. and affiliates,
// MIT license).
#include "LinuxNetworking.h"

#include "BlobStore.h"
#include "SoupNetworking.h"

#include <FBReactNativeSpec/FBReactNativeSpecJSI.h>
#include <glib.h>
#include <glog/logging.h>
#include <react/bridging/Promise.h>

#include <atomic>
#include <cerrno>
#include <mutex>
#include <optional>
#include <unordered_map>

using namespace facebook::react;
namespace jsi = facebook::jsi;
using jsi::Runtime;

namespace rngtk {

namespace {

// ---------------------------------------------------------------------------
// Text

constexpr char kReplacement[] = "\xEF\xBF\xBD";  // U+FFFD

std::string lower(std::string s) {
  for (char &c : s) c = g_ascii_tolower(c);
  return s;
}

std::string trim(const std::string &s) {
  size_t b = 0, e = s.size();
  while (b < e && g_ascii_isspace(s[b])) b++;
  while (e > b && g_ascii_isspace(s[e - 1])) e--;
  return s.substr(b, e - b);
}

// The charset parameter of a Content-Type ("" if none).
std::string charsetOf(const std::string &contentType) {
  size_t pos = 0;
  while ((pos = contentType.find(';', pos)) != std::string::npos) {
    pos++;
    size_t end = contentType.find(';', pos);
    std::string param =
        trim(contentType.substr(pos, end == std::string::npos ? end : end - pos));
    size_t eq = param.find('=');
    if (eq != std::string::npos && lower(trim(param.substr(0, eq))) == "charset") {
      std::string value = trim(param.substr(eq + 1));
      if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value = value.substr(1, value.size() - 2);
      }
      return value;
    }
  }
  return "";
}

bool isUtf8(const std::string &charset) {
  std::string c = lower(trim(charset));
  return c.empty() || c == "utf-8" || c == "utf8" || c == "unicode-1-1-utf-8";
}

// Valid UTF-8 from `p[0, n)`: each byte that doesn't start a valid
// sequence becomes U+FFFD. NUL bytes are kept.
void appendValidUtf8(std::string &out, const char *p, size_t n) {
  const char *end = p + n;
  while (p < end) {
    auto c = static_cast<unsigned char>(*p);
    if (c < 0x80) {
      out += *p++;
      continue;
    }
    gunichar ch = g_utf8_get_char_validated(p, end - p);
    if (ch == static_cast<gunichar>(-1) || ch == static_cast<gunichar>(-2)) {
      out += kReplacement;
      p++;
    } else {
      size_t len = g_utf8_skip[c];
      out.append(p, len);
      p += len;
    }
  }
}

// Decodes a body that arrives in pieces: a character split between pieces
// waits for the next one.
class TextDecoder {
 public:
  explicit TextDecoder(const std::string &charset) {
    if (!isUtf8(charset)) {
      iconv_ = g_iconv_open("UTF-8", trim(charset).c_str());
      if (iconv_ == reinterpret_cast<GIConv>(-1)) {
        LOG(WARNING) << "Unknown charset \"" << charset << "\": decoding as UTF-8";
      }
    }
  }
  ~TextDecoder() {
    if (iconv_ != reinterpret_cast<GIConv>(-1)) g_iconv_close(iconv_);
  }
  TextDecoder(const TextDecoder &) = delete;
  TextDecoder &operator=(const TextDecoder &) = delete;

  std::string decode(const std::string &bytes, bool last) {
    std::string data = tail_ + bytes;
    tail_.clear();
    std::string out;
    if (iconv_ != reinterpret_cast<GIConv>(-1)) {
      decodeIconv(data, last, out);
    } else {
      decodeUtf8(data, last, out);
    }
    return out;
  }

 private:
  void decodeUtf8(std::string &data, bool last, std::string &out) {
    if (bom_) {
      // A leading byte order mark isn't part of the text.
      static const std::string kBom = "\xEF\xBB\xBF";
      if (!last && data.size() < kBom.size() && kBom.compare(0, data.size(), data) == 0) {
        tail_ = data;
        return;
      }
      bom_ = false;
      if (data.compare(0, kBom.size(), kBom) == 0) data.erase(0, kBom.size());
    }
    size_t cut = data.size();
    if (!last) {
      // Hold back an incomplete sequence at the end.
      for (size_t i = data.size(); i > 0 && data.size() - i < 4; i--) {
        auto c = static_cast<unsigned char>(data[i - 1]);
        if ((c & 0xC0) == 0x80) continue;  // continuation byte
        size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (data.size() - (i - 1) < need) cut = i - 1;
        break;
      }
    }
    appendValidUtf8(out, data.data(), cut);
    tail_ = data.substr(cut);
  }

  void decodeIconv(const std::string &data, bool last, std::string &out) {
    const char *in = data.data();
    gsize inLeft = data.size();
    std::string buf(4 * data.size() + 16, '\0');
    while (inLeft > 0) {
      char *outp = buf.data();
      gsize outLeft = buf.size();
      gsize r = g_iconv(iconv_, const_cast<gchar **>(&in), &inLeft, &outp, &outLeft);
      out.append(buf.data(), buf.size() - outLeft);
      if (r != static_cast<gsize>(-1)) break;
      if (errno == E2BIG) continue;
      if (errno == EINVAL) {  // incomplete at the end
        if (last) {
          out += kReplacement;
        } else {
          tail_.assign(in, inLeft);
        }
        break;
      }
      // EILSEQ: one byte that doesn't decode.
      out += kReplacement;
      in++;
      inLeft--;
    }
  }

  GIConv iconv_ = reinterpret_cast<GIConv>(-1);
  std::string tail_;
  bool bom_ = true;
};

std::string base64(const std::string &bytes) {
  gchar *encoded = g_base64_encode(reinterpret_cast<const guchar *>(bytes.data()),
                                   bytes.size());
  std::string s = encoded;
  g_free(encoded);
  return s;
}

// ---------------------------------------------------------------------------
// JS values

std::optional<std::string> stringProp(Runtime &rt, const jsi::Object &obj, const char *name) {
  jsi::Value v = obj.getProperty(rt, name);
  if (!v.isString()) return std::nullopt;
  return v.getString(rt).utf8(rt);
}

std::optional<double> numberProp(Runtime &rt, const jsi::Object &obj, const char *name) {
  jsi::Value v = obj.getProperty(rt, name);
  if (!v.isNumber()) return std::nullopt;
  return v.getNumber();
}

// A Blob's data ({blobId, offset, size, type}).
struct BlobRef {
  std::string blobId;
  long long offset = 0;
  long long size = -1;
  std::string type;
};

std::optional<BlobRef> blobRef(Runtime &rt, const jsi::Value &value) {
  if (!value.isObject()) return std::nullopt;
  jsi::Object obj = value.getObject(rt);
  auto id = stringProp(rt, obj, "blobId");
  if (!id) return std::nullopt;
  BlobRef ref{*id};
  ref.offset = static_cast<long long>(numberProp(rt, obj, "offset").value_or(0));
  ref.size = static_cast<long long>(numberProp(rt, obj, "size").value_or(-1));
  ref.type = stringProp(rt, obj, "type").value_or("");
  return ref;
}

std::optional<std::string> blobBytes(const BlobRef &ref) {
  return BlobStore::get().resolve(ref.blobId, ref.offset, ref.size);
}

// [[name, value], ...] (FormData part headers).
http::Headers headerPairs(Runtime &rt, const jsi::Value &value) {
  http::Headers headers;
  if (!value.isObject() || !value.getObject(rt).isArray(rt)) return headers;
  jsi::Array array = value.getObject(rt).getArray(rt);
  for (size_t i = 0; i < array.size(rt); i++) {
    jsi::Value pair = array.getValueAtIndex(rt, i);
    if (!pair.isObject() || !pair.getObject(rt).isArray(rt)) continue;
    jsi::Array kv = pair.getObject(rt).getArray(rt);
    if (kv.size(rt) < 2) continue;
    jsi::Value k = kv.getValueAtIndex(rt, 0), v = kv.getValueAtIndex(rt, 1);
    if (!k.isString() || !v.isString()) continue;
    headers.emplace_back(k.getString(rt).utf8(rt), v.getString(rt).utf8(rt));
  }
  return headers;
}

// A Blob appended to FormData: FormData.getParts spreads the Blob's own
// properties into the part, so its BlobData is `_data` (`data` is a getter
// on Blob's prototype); `data` too, for a plain object.
std::optional<BlobRef> blobPart(Runtime &rt, const jsi::Object &part) {
  if (auto ref = blobRef(rt, part.getProperty(rt, "_data"))) return ref;
  return blobRef(rt, part.getProperty(rt, "data"));
}

bool hasHeader(const http::Headers &headers, const char *name) {
  for (const auto &[k, v] : headers) {
    if (g_ascii_strcasecmp(k.c_str(), name) == 0) return true;
  }
  return false;
}

// Response headers as XMLHttpRequest takes them: an object, one key per
// header, repeated headers joined with ", " (as on Android).
jsi::Object headersObject(Runtime &rt, const http::Headers &headers) {
  std::vector<std::pair<std::string, std::string>> merged;
  for (const auto &[name, value] : headers) {
    bool found = false;
    for (auto &[n, v] : merged) {
      if (g_ascii_strcasecmp(n.c_str(), name.c_str()) == 0) {
        v += ", " + value;
        found = true;
        break;
      }
    }
    if (!found) merged.emplace_back(name, value);
  }
  jsi::Object obj(rt);
  for (const auto &[name, value] : merged) {
    obj.setProperty(rt, name.c_str(), jsi::String::createFromUtf8(rt, value));
  }
  return obj;
}

// ---------------------------------------------------------------------------
// Networking

// Request tokens by id, safe against the races between storing a token,
// its callbacks, cancel and module shutdown (see NetworkingModule.cpp).
class Requests {
 public:
  ~Requests() = default;

  bool reserve(uint32_t id) {
    if (stopped_) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    tokens_.emplace(id, nullptr);
    return true;
  }

  void store(uint32_t id, std::unique_ptr<http::IRequestToken> token) {
    if (!stopped_) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto it = tokens_.find(id); it != tokens_.end()) {
        it->second = std::move(token);
        return;
      }
    }
    // Shutting down, or the request already finished.
    if (token) token->cancel();
  }

  bool erase(uint32_t id) {
    if (stopped_) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return tokens_.erase(id) > 0;
  }

  void cancel(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = tokens_.find(id); it != tokens_.end()) {
      if (it->second) it->second->cancel();
      tokens_.erase(it);
    }
  }

  void stop() {
    stopped_ = true;
    decltype(tokens_) copy;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      copy.swap(tokens_);
    }
    for (auto &[id, token] : copy) {
      if (token) token->cancel();
    }
  }

  bool isStopped() const { return stopped_; }

 private:
  std::mutex mutex_;
  std::unordered_map<uint32_t, std::unique_ptr<http::IRequestToken>> tokens_;
  std::atomic<bool> stopped_{false};
};

// One response as it arrives (network thread only).
struct Response {
  std::string responseType;
  std::string url;
  std::string contentType;
  std::unique_ptr<TextDecoder> decoder;  // incremental text
  int64_t progress = 0;
  int64_t total = -1;
};

class NetworkingModule : public NativeNetworkingAndroidCxxSpec<NetworkingModule>,
                         public std::enable_shared_from_this<NetworkingModule> {
 public:
  explicit NetworkingModule(std::shared_ptr<CallInvoker> jsInvoker)
      : NativeNetworkingAndroidCxxSpec(std::move(jsInvoker)) {}

  ~NetworkingModule() override { requests_.stop(); }

  void sendRequest(Runtime &rt, std::string method, std::string url, uint32_t requestId,
                   http::Headers headers, jsi::Object data, std::string responseType,
                   bool useIncrementalUpdates, uint32_t timeout, bool withCredentials) {
    if (!requests_.reserve(requestId)) return;

    HttpRequest request{.method = std::move(method),
                        .url = std::move(url),
                        .headers = std::move(headers),
                        .timeout = timeout,
                        .withCredentials = withCredentials};
    std::string error = readBody(rt, data, request);
    if (!error.empty()) {
      didComplete(requestId, error, false);
      return;
    }

    bool incremental = responseType == "text" && useIncrementalUpdates;
    bool progressUpdates = responseType != "text" && useIncrementalUpdates;
    auto response = std::make_shared<Response>();
    response->responseType = responseType;
    std::weak_ptr<NetworkingModule> weak = weak_from_this();

    http::NetworkCallbacks callbacks{
        .onUploadProgress =
            [weak, requestId](int64_t progress, int64_t total) {
              if (auto self = weak.lock()) {
                self->emit("didSendNetworkData", [=](Runtime &rt, auto &args) {
                  args.emplace_back(jsi::Array::createWithElements(
                      rt, static_cast<double>(requestId), static_cast<double>(progress),
                      static_cast<double>(total)));
                });
              }
            },
        .onResponse =
            [weak, requestId, response](uint16_t status, http::Headers headers) {
              for (const auto &[name, value] : headers) {
                if (g_ascii_strcasecmp(name.c_str(), "Content-Type") == 0) {
                  response->contentType = value;
                  break;
                }
              }
              response->decoder =
                  std::make_unique<TextDecoder>(charsetOf(response->contentType));
              if (auto self = weak.lock()) {
                self->emit("didReceiveNetworkResponse",
                           [=, url = response->url](Runtime &rt, auto &args) {
                             args.emplace_back(jsi::Array::createWithElements(
                                 rt, static_cast<double>(requestId),
                                 static_cast<double>(status), headersObject(rt, headers),
                                 jsi::String::createFromUtf8(rt, url)));
                           });
              }
            },
        .onBody =
            [weak, requestId, response](std::unique_ptr<folly::IOBuf> buf) {
              if (auto self = weak.lock()) {
                self->didReceiveData(requestId, *response, buf->toString());
              }
            },
        .onBodyIncremental =
            [weak, requestId, response](int64_t progress, int64_t total,
                                        std::unique_ptr<folly::IOBuf> buf) -> int64_t {
              std::string bytes = buf->toString();
              response->progress = progress;
              response->total = total;
              if (!response->decoder) {
                response->decoder = std::make_unique<TextDecoder>("");
              }
              std::string text = response->decoder->decode(bytes, false);
              if (auto self = weak.lock(); self && !text.empty()) {
                self->emitIncremental(requestId, std::move(text), progress, total);
              }
              // All taken: the decoder keeps a split sequence itself.
              return static_cast<int64_t>(bytes.size());
            },
        .onBodyProgress =
            [weak, requestId](int64_t loaded, int64_t total) {
              if (auto self = weak.lock()) {
                self->emit("didReceiveNetworkDataProgress", [=](Runtime &rt, auto &args) {
                  args.emplace_back(jsi::Array::createWithElements(
                      rt, static_cast<double>(requestId), static_cast<double>(loaded),
                      static_cast<double>(total)));
                });
              }
            },
        .onResponseComplete =
            [weak, requestId, response, incremental](const std::string &error,
                                                    bool timedOut) {
              auto self = weak.lock();
              if (!self) return;
              if (incremental && response->decoder) {
                std::string rest = response->decoder->decode("", true);
                if (!rest.empty()) {
                  self->emitIncremental(requestId, std::move(rest), response->progress,
                                        response->total);
                }
              }
              self->didComplete(requestId, error, timedOut);
            },
        .sendIncrementalUpdates = incremental,
        .sendProgressUpdates = progressUpdates,
    };
    auto token = sendHttpRequest(std::move(callbacks), std::move(request),
                                 [response](const std::string &url) { response->url = url; });
    if (token) requests_.store(requestId, std::move(token));
  }

  void abortRequest(Runtime &, uint32_t requestId) { requests_.cancel(requestId); }

  void clearCookies(Runtime &, AsyncCallback<bool> callback) {
    rngtk::clearCookies([callback](bool hadCookies) mutable { callback(hadCookies); });
  }

  void addListener(Runtime &, std::string) {}
  void removeListeners(Runtime &, uint32_t) {}

 private:
  using ArgFactory = std::function<void(Runtime &, std::vector<jsi::Value> &)>;

  void emit(const std::string &event, ArgFactory args) {
    if (requests_.isStopped()) return;
    emitDeviceEvent(event, std::move(args));
  }

  void emitIncremental(uint32_t requestId, std::string text, int64_t progress,
                       int64_t total) {
    emit("didReceiveNetworkIncrementalData",
         [=, text = std::move(text)](Runtime &rt, auto &args) {
           args.emplace_back(jsi::Array::createWithElements(
               rt, static_cast<double>(requestId), jsi::String::createFromUtf8(rt, text),
               static_cast<double>(progress), static_cast<double>(total)));
         });
  }

  void didReceiveData(uint32_t requestId, const Response &response, std::string body) {
    if (response.responseType == "blob") {
      // Mime type essence, as XMLHttpRequest's Blob type.
      std::string type = lower(trim(response.contentType));
      auto size = static_cast<double>(body.size());
      std::string blobId = BlobStore::get().add(std::move(body), type);
      emit("didReceiveNetworkData", [=](Runtime &rt, auto &args) {
        jsi::Object blob(rt);
        blob.setProperty(rt, "blobId", jsi::String::createFromUtf8(rt, blobId));
        blob.setProperty(rt, "offset", 0);
        blob.setProperty(rt, "size", size);
        blob.setProperty(rt, "type", jsi::String::createFromUtf8(rt, type));
        blob.setProperty(rt, "lastModified", static_cast<double>(g_get_real_time() / 1000));
        args.emplace_back(
            jsi::Array::createWithElements(rt, static_cast<double>(requestId), std::move(blob)));
      });
      return;
    }
    std::string value = response.responseType == "base64"
                            ? base64(body)
                            : decodeText(body, charsetOf(response.contentType));
    emit("didReceiveNetworkData", [=, value = std::move(value)](Runtime &rt, auto &args) {
      args.emplace_back(jsi::Array::createWithElements(
          rt, static_cast<double>(requestId), jsi::String::createFromUtf8(rt, value)));
    });
  }

  void didComplete(uint32_t requestId, const std::string &error, bool timedOut) {
    if (requests_.isStopped() || !requests_.erase(requestId)) return;
    emit("didCompleteNetworkResponse", [=](Runtime &rt, auto &args) {
      if (error.empty() && !timedOut) {
        args.emplace_back(jsi::Array::createWithElements(rt, static_cast<double>(requestId)));
      } else {
        args.emplace_back(jsi::Array::createWithElements(
            rt, static_cast<double>(requestId), jsi::String::createFromUtf8(rt, error),
            timedOut));
      }
    });
  }

  // The request body XMLHttpRequest sent ({string}, {base64}, {formData},
  // {blob}, {uri}); returns an error message, or "".
  static std::string readBody(Runtime &rt, const jsi::Object &data, HttpRequest &request) {
    if (auto s = stringProp(rt, data, "string")) {
      request.body.string = std::move(*s);
      return "";
    }
    if (auto s = stringProp(rt, data, "base64")) {
      request.body.base64 = std::move(*s);
      return "";
    }
    jsi::Value blob = data.getProperty(rt, "blob");
    if (!blob.isUndefined() && !blob.isNull()) {
      auto ref = blobRef(rt, blob);
      auto bytes = ref ? blobBytes(*ref) : std::nullopt;
      if (!bytes) return "The Blob sent was released or is invalid";
      if (!ref->type.empty() && !hasHeader(request.headers, "Content-Type")) {
        request.headers.emplace_back("Content-Type", ref->type);
      }
      request.rawBody = std::move(*bytes);
      return "";
    }
    jsi::Value formData = data.getProperty(rt, "formData");
    if (formData.isObject() && formData.getObject(rt).isArray(rt)) {
      jsi::Array parts = formData.getObject(rt).getArray(rt);
      http::FormData fields;
      for (size_t i = 0; i < parts.size(rt); i++) {
        jsi::Value partValue = parts.getValueAtIndex(rt, i);
        if (!partValue.isObject()) return "Unrecognized FormData part";
        jsi::Object part = partValue.getObject(rt);
        http::FormDataField field;
        field.fieldName = stringProp(rt, part, "fieldName").value_or("");
        field.headers = headerPairs(rt, part.getProperty(rt, "headers"));
        if (auto s = stringProp(rt, part, "string")) {
          field.string = std::move(*s);
        } else if (auto uri = stringProp(rt, part, "uri")) {
          field.uri = std::move(*uri);
        } else if (auto ref = blobPart(rt, part)) {
          // A Blob appended to FormData (its own properties spread in).
          auto bytes = blobBytes(*ref);
          if (!bytes) return "A FormData Blob was released or is invalid";
          field.string = std::move(*bytes);
        } else {
          return "Unrecognized FormData part";
        }
        fields.push_back(std::move(field));
      }
      request.body.formData = std::move(fields);
      return "";
    }
    if (auto uri = stringProp(rt, data, "uri")) {
      auto bytes = readLocalUri(*uri);
      if (!bytes) return "Could not read " + *uri;
      request.rawBody = std::move(*bytes);
    }
    return "";
  }

  Requests requests_;
};

// ---------------------------------------------------------------------------
// Blobs

// Frees a Blob's bytes when JS collects the Blob (BlobManager's
// global.__blobCollectorProvider, as on Android and iOS).
class BlobCollector : public jsi::HostObject {
 public:
  explicit BlobCollector(std::string blobId) : blobId_(std::move(blobId)) {}
  ~BlobCollector() override { BlobStore::get().remove(blobId_); }

 private:
  std::string blobId_;
};

class BlobModule : public NativeBlobModuleCxxSpec<BlobModule> {
 public:
  explicit BlobModule(std::shared_ptr<CallInvoker> jsInvoker)
      : NativeBlobModuleCxxSpec(std::move(jsInvoker)) {}

  jsi::Object getConstants(Runtime &rt) {
    installCollector(rt);
    jsi::Object constants(rt);
    constants.setProperty(rt, "BLOB_URI_SCHEME", jsi::String::createFromAscii(rt, "blob"));
    constants.setProperty(rt, "BLOB_URI_HOST", jsi::Value::null());
    return constants;
  }

  // The Networking module always handles 'blob' responses and Blob bodies.
  void addNetworkingHandler(Runtime &rt) { installCollector(rt); }

  // WebSocket messages are text only (SoupWebSocketClient).
  void addWebSocketHandler(Runtime &, double) {}
  void removeWebSocketHandler(Runtime &, double) {}
  void sendOverSocket(Runtime &, jsi::Object, double) {
    LOG(WARNING) << "WebSocket: sending a Blob isn't supported on Linux";
  }

  void createFromParts(Runtime &rt, jsi::Array parts, std::string withId) {
    installCollector(rt);
    std::string data;
    for (size_t i = 0; i < parts.size(rt); i++) {
      jsi::Value value = parts.getValueAtIndex(rt, i);
      if (!value.isObject()) continue;
      jsi::Object part = value.getObject(rt);
      std::string type = stringProp(rt, part, "type").value_or("");
      if (type == "string") {
        data += stringProp(rt, part, "data").value_or("");
      } else if (type == "blob") {
        auto ref = blobRef(rt, part.getProperty(rt, "data"));
        auto bytes = ref ? blobBytes(*ref) : std::nullopt;
        if (!bytes) {
          throw jsi::JSError(rt, "Blob part was released or is invalid");
        }
        data += *bytes;
      } else {
        throw jsi::JSError(rt, "Invalid type for blob: " + type);
      }
    }
    BlobStore::get().store(withId, std::move(data));
  }

  void release(Runtime &, std::string blobId) { BlobStore::get().remove(blobId); }

 private:
  void installCollector(Runtime &rt) {
    if (collectorInstalled_) return;
    collectorInstalled_ = true;
    auto provider = jsi::Function::createFromHostFunction(
        rt, jsi::PropNameID::forAscii(rt, "__blobCollectorProvider"), 1,
        [](Runtime &rt, const jsi::Value &, const jsi::Value *args,
           size_t count) -> jsi::Value {
          if (count < 1 || !args[0].isString()) return jsi::Value::null();
          return jsi::Object::createFromHostObject(
              rt, std::make_shared<BlobCollector>(args[0].getString(rt).utf8(rt)));
        });
    rt.global().setProperty(rt, "__blobCollectorProvider", std::move(provider));
  }

  bool collectorInstalled_ = false;
};

class FileReaderModule : public NativeFileReaderModuleCxxSpec<FileReaderModule> {
 public:
  explicit FileReaderModule(std::shared_ptr<CallInvoker> jsInvoker)
      : NativeFileReaderModuleCxxSpec(std::move(jsInvoker)) {}

  AsyncPromise<std::string> readAsDataURL(Runtime &rt, jsi::Object data) {
    AsyncPromise<std::string> promise(rt, jsInvoker_);
    auto ref = blobRef(rt, jsi::Value(rt, data));
    auto bytes = ref ? blobBytes(*ref) : std::nullopt;
    if (!bytes) {
      promise.reject(Error("The specified blob is invalid"));
      return promise;
    }
    std::string type = ref->type.empty() ? "application/octet-stream" : ref->type;
    promise.resolve("data:" + type + ";base64," + base64(*bytes));
    return promise;
  }

  AsyncPromise<std::string> readAsText(Runtime &rt, jsi::Object data, std::string encoding) {
    AsyncPromise<std::string> promise(rt, jsInvoker_);
    auto ref = blobRef(rt, jsi::Value(rt, data));
    auto bytes = ref ? blobBytes(*ref) : std::nullopt;
    if (!bytes) {
      promise.reject(Error("The specified blob is invalid"));
      return promise;
    }
    promise.resolve(decodeText(*bytes, encoding));
    return promise;
  }
};

}  // namespace

std::string decodeText(const std::string &bytes, const std::string &charset) {
  TextDecoder decoder(charset);
  return decoder.decode(bytes, true);
}

std::shared_ptr<TurboModule> makeNetworkingModule(
    const std::string &name, const std::shared_ptr<CallInvoker> &jsInvoker) {
  if (name == NetworkingModule::kModuleName) {
    return std::make_shared<NetworkingModule>(jsInvoker);
  }
  if (name == BlobModule::kModuleName) return std::make_shared<BlobModule>(jsInvoker);
  if (name == FileReaderModule::kModuleName) {
    return std::make_shared<FileReaderModule>(jsInvoker);
  }
  return nullptr;
}

}  // namespace rngtk
