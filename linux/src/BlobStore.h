// The bytes behind JS Blobs: what BlobModule stores, FileReaderModule reads,
// and the networking module sends (Blob request bodies, FormData parts) and
// fills (responseType 'blob', blob: URLs). Any thread.
//
// A Blob in JS is {blobId, offset, size, type}: a view of a stored entry,
// so slices share the bytes.
#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace rngtk {

class BlobStore {
 public:
  static BlobStore &get();

  void store(const std::string &blobId, std::string data, std::string type = "");
  // A new id for `data`.
  std::string store(std::string data, std::string type = "");
  void remove(const std::string &blobId);

  // Bytes [offset, offset + size) of the entry; size < 0 means to the end.
  // Nothing if there is no such entry or the range doesn't fit.
  std::optional<std::string> resolve(const std::string &blobId, long long offset = 0,
                                     long long size = -1) const;
  // The type the entry was stored with ("" if none or no entry).
  std::string type(const std::string &blobId) const;

  // blob:<id>?offset=<o>&size=<s> (URL.createObjectURL's form): the bytes,
  // and the entry's type.
  std::optional<std::string> resolveURL(const std::string &url,
                                        std::string *type = nullptr) const;

 private:
  struct Entry {
    std::string data;
    std::string type;
  };
  mutable std::mutex mutex_;
  std::map<std::string, Entry> blobs_;
};

}  // namespace rngtk
