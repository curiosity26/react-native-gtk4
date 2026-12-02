#include "BlobStore.h"

#include <glib.h>

#include <cstdlib>

namespace rngtk {

BlobStore &BlobStore::get() {
  // Never destroyed: network callbacks may still read it during exit.
  static auto *instance = new BlobStore();
  return *instance;
}

void BlobStore::store(const std::string &blobId, std::string data, std::string type) {
  std::lock_guard<std::mutex> lock(mutex_);
  blobs_[blobId] = Entry{std::move(data), std::move(type)};
}

std::string BlobStore::store(std::string data, std::string type) {
  gchar *uuid = g_uuid_string_random();
  std::string blobId = uuid;
  g_free(uuid);
  store(blobId, std::move(data), std::move(type));
  return blobId;
}

void BlobStore::remove(const std::string &blobId) {
  std::lock_guard<std::mutex> lock(mutex_);
  blobs_.erase(blobId);
}

std::optional<std::string> BlobStore::resolve(const std::string &blobId, long long offset,
                                              long long size) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = blobs_.find(blobId);
  if (it == blobs_.end()) return std::nullopt;
  const std::string &data = it->second.data;
  long long length = static_cast<long long>(data.size());
  if (offset < 0 || offset > length) return std::nullopt;
  if (size < 0) size = length - offset;
  if (size > length - offset) return std::nullopt;
  return data.substr(static_cast<size_t>(offset), static_cast<size_t>(size));
}

std::string BlobStore::type(const std::string &blobId) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = blobs_.find(blobId);
  return it == blobs_.end() ? "" : it->second.type;
}

std::optional<std::string> BlobStore::resolveURL(const std::string &url,
                                                 std::string *type) const {
  if (g_ascii_strncasecmp(url.c_str(), "blob:", 5) != 0) return std::nullopt;
  std::string rest = url.substr(5);
  // A host form (blob://host/id) is accepted too.
  if (rest.rfind("//", 0) == 0) {
    size_t slash = rest.find('/', 2);
    rest = slash == std::string::npos ? "" : rest.substr(slash + 1);
  }
  std::string query;
  size_t q = rest.find('?');
  if (q != std::string::npos) {
    query = rest.substr(q + 1);
    rest = rest.substr(0, q);
  }
  size_t hash = query.find('#');
  if (hash != std::string::npos) query = query.substr(0, hash);
  long long offset = 0, size = -1;
  size_t start = 0;
  while (start <= query.size()) {
    size_t end = query.find('&', start);
    if (end == std::string::npos) end = query.size();
    std::string pair = query.substr(start, end - start);
    size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      std::string key = pair.substr(0, eq), value = pair.substr(eq + 1);
      char *endp = nullptr;
      long long n = std::strtoll(value.c_str(), &endp, 10);
      bool ok = !value.empty() && endp && *endp == '\0';
      if (ok && key == "offset") offset = n;
      if (ok && key == "size") size = n;
    }
    start = end + 1;
  }
  if (rest.empty()) return std::nullopt;
  if (type) *type = this->type(rest);
  return resolve(rest, offset, size);
}

}  // namespace rngtk
