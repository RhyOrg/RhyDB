#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <ostream>
#include <streambuf>
#include <string>

#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/Net/HTTPServerResponse.h>

namespace rhydb_app {

/// The body of a response whose size is not known up front, e.g. a query result.
///
/// Collects the body in memory up to `buffer_limit` bytes. A body that stays within the limit is
/// sent with a `Content-Length` by `finish()`. So until the limit is exceeded, nothing is sent and
/// a failure can still be answered with an error status, and the connection can be kept alive.
///
/// A body that exceeds the limit is streamed from then on with bounded memory: in chunked transfer
/// coding to HTTP/1.1 clients, delimited by closing the connection for HTTP/1.0 clients. Once that
/// happened, a failure can only be signalled by aborting the connection (see ErrorRequestHandler),
/// which clients see as a chunked body without its terminating chunk.
///
/// Flushes send what was written, but only once `send_on_flush_after` has passed since the stream
/// was created, so that a body that is complete within that time keeps its `Content-Length`.
/// Without it, flushes do not reach the network and the body is sent in blocks of Poco's stream
/// buffer size.
class ResponseBodyStream : public std::ostream {
   class Buffer : public std::streambuf {
     public:
      Poco::Net::HTTPServerRequest& request;
      Poco::Net::HTTPServerResponse& response;
      size_t buffer_limit;
      std::optional<std::chrono::steady_clock::time_point> send_on_flush_from;
      std::string buffered_body;
      std::ostream* network_stream = nullptr;

      Buffer(
         Poco::Net::HTTPServerRequest& request,
         Poco::Net::HTTPServerResponse& response,
         size_t buffer_limit,
         std::optional<std::chrono::milliseconds> send_on_flush_after
      );

      void startStreaming();

     protected:
      std::streamsize xsputn(const char* data, std::streamsize count) override;
      int_type overflow(int_type character) override;
      int sync() override;
   };

   Buffer buffer;

  public:
   static constexpr size_t DEFAULT_BUFFER_LIMIT = size_t{16} * 1024 * 1024;
   static constexpr std::chrono::milliseconds DEFAULT_SEND_ON_FLUSH_AFTER{50};

   ResponseBodyStream(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response,
      size_t buffer_limit = DEFAULT_BUFFER_LIMIT,
      std::optional<std::chrono::milliseconds> send_on_flush_after = DEFAULT_SEND_ON_FLUSH_AFTER
   );

   /// Sends the buffered body, or the rest of the streamed body. Call only after the whole body
   /// was written successfully. Throws if a write to this stream failed, so that a body cut short
   /// is not sent as a complete one.
   void finish();

   [[nodiscard]] bool isStreaming() const;
};

}  // namespace rhydb_app
