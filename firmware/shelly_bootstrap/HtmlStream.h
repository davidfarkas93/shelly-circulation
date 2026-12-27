#pragma once
#include <Arduino.h>
#include <WebServer.h>

// Send flash-backed fragments directly: growing one large String can silently
// drop a complete JS module when ESP heap fragmentation prevents realloc().
class HtmlStream {
 public:
  explicit HtmlStream(WebServer& server):server_(server) {
    server_.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server_.send(200,"text/html; charset=utf-8","");
  }
  void operator+=(const __FlashStringHelper* content) {
    if(content && *reinterpret_cast<const char*>(content))
      server_.sendContent_P(reinterpret_cast<PGM_P>(content));
  }
  void operator+=(const String& content) {
    // A zero-sized HTTP chunk terminates the response. An empty SSID/token
    // fragment must never terminate the page before its scripts are sent.
    if(content.length())server_.sendContent(content);
  }
  void finish(){server_.sendContent("");}
 private:
  WebServer& server_;
};
