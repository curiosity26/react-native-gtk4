// The TurboModules behind XMLHttpRequest, fetch and Blob on Linux, in the
// shapes React Native's JS calls on Android:
//
// - Networking: replaces ReactCxxPlatform's NetworkingModule, which on
//   React Native 0.83-0.88 ignores withCredentials, only logs
//   clearCookies, reports the request URL as the response URL, sends
//   response headers as [name, value] pairs (XMLHttpRequest wants an
//   object, so Response.headers came out empty), can't take Blob bodies,
//   ignores responseType ('base64', 'blob') and the response charset, and
//   passes incremental text on without holding back a UTF-8 sequence split
//   between reads.
// - BlobModule and FileReaderModule: Blob, FileReader and URL.createObjectURL
//   (blob: URLs), with the bytes in BlobStore. With them whatwg-fetch reads
//   bodies as Blobs, so text() and json() decode UTF-8 properly.
//
// The HTTP work is SoupNetworking's (rngtk::sendHttpRequest).
#pragma once

#include <ReactCommon/CallInvoker.h>
#include <ReactCommon/TurboModule.h>

#include <memory>
#include <string>

namespace rngtk {

// The module named `name` (Networking, BlobModule, FileReaderModule), or
// null.
std::shared_ptr<facebook::react::TurboModule> makeNetworkingModule(
    const std::string &name,
    const std::shared_ptr<facebook::react::CallInvoker> &jsInvoker);

// UTF-8 from `bytes` in `charset` (a Content-Type charset or FileReader
// encoding label; "" for UTF-8), with U+FFFD for what doesn't decode.
std::string decodeText(const std::string &bytes, const std::string &charset);

}  // namespace rngtk
