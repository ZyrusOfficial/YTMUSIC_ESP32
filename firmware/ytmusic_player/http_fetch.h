// Small HTTP(S) GET helper for JSON and playlists (LittleFS-sized responses). Audio streams do
// NOT go through here — the audio engine owns its own streaming connection.
#pragma once
#include <Arduino.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include "config.h"
#include "urltools.h"

namespace yt {

class HttpFetcher {
 public:
  // GETs `url` into `out` (NUL-terminated). Returns the body length, or -1 on any failure.
  // Handles query strings, chunked or identity bodies, and HTTP errors.
  static long get(const char* url, char* out, size_t max, uint32_t timeoutMs = HTTP_TIMEOUT_MS) {
    return getFull(url, out, max, timeoutMs);
  }

  static long getFull(const char* url, char* out, size_t max, uint32_t timeoutMs = HTTP_TIMEOUT_MS) {
    if (max < 2) return -1;
    out[0] = 0;
    UrlParts u;
    if (!urlParse(url, u)) return -1;

    WiFiClient plain;
    WiFiClientSecure secure;
    WiFiClient* c = &plain;
    if (u.https()) {
      if (TLS_INSECURE) secure.setInsecure();
      c = &secure;
    }
    // Stream::setTimeout is MILLISECONDS, and on Arduino core 3.x (NetworkClient) it is
    // ALSO the connect() timeout and SO_RCVTIMEO/SO_SNDTIMEO. Passing seconds here (an
    // earlier bug: timeoutMs/1000) made every connection time out in 15 ms.
    c->setTimeout(timeoutMs);
    if (!c->connect(u.host, urlDefaultPort(u))) return -1;

    char path[384];
    snprintf(path, sizeof(path), "%s%s%s", u.path, u.query[0] ? "?" : "", u.query);
    c->printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: YTMUSIC-ESP32\r\nAccept: application/json, audio/x-mpegurl, */*\r\nConnection: close\r\n\r\n",
              path, u.host);
    return readBody(*c, out, max, timeoutMs);
  }

 private:
  static long readBody(WiFiClient& c, char* out, size_t max, uint32_t timeoutMs) {
    // read the header block, then the body until EOF/limit
    uint32_t start = millis();
    bool inHeader = true;
    int status = 0;
    size_t o = 0;
    char line[256];
    size_t lineLen = 0;
    bool chunked = false;
    size_t contentLen = 0;
    while (millis() - start < timeoutMs) {
      if (!c.available()) {
        if (!c.connected()) break;
        delay(2);
        continue;
      }
      char ch = (char)c.read();
      if (inHeader) {
        if (ch == '\n') {
          line[lineLen] = 0;
          if (lineLen == 0) {
            inHeader = false;
            if (status != 200) return -1;
            continue;
          }
          if (status == 0 && strncmp(line, "HTTP/", 5) == 0) {
            const char* sp = strchr(line, ' ');
            status = sp ? atoi(sp + 1) : 0;
          } else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0 && strstr(line, "chunked")) {
            chunked = true;
          } else if (strncasecmp(line, "Content-Length:", 15) == 0) {
            contentLen = (size_t)atol(line + 15);
          }
          lineLen = 0;
        } else if (ch != '\r') {
          if (lineLen + 1 < sizeof(line)) line[lineLen++] = ch;
        }
        continue;
      }
      // body
      if (chunked) {
        // minimal chunked reader: size line, data, CRLF
        if (!c.available() && !c.connected()) break;
        // read size line
        lineLen = 0;
        while (millis() - start < timeoutMs) {
          if (!c.available()) {
            if (!c.connected()) return -1;
            delay(1);
            continue;
          }
          ch = (char)c.read();
          if (ch == '\n') break;
          if (ch != '\r' && lineLen + 1 < sizeof(line)) line[lineLen++] = ch;
        }
        line[lineLen] = 0;
        long chunk = strtol(line, nullptr, 16);
        if (chunk <= 0) break;
        for (long i = 0; i < chunk; i++) {
          while (!c.available()) {
            if (!c.connected()) return -1;
            if (millis() - start > timeoutMs) return -1;
            delay(1);
          }
          if (o + 1 < max) out[o++] = (char)c.read();
          else c.read();  // drain
        }
        c.read();  // CR (LF read with next size line)
      } else {
        if (o + 1 < max) out[o++] = ch;
        if (contentLen && o >= contentLen) break;
      }
    }
    out[o] = 0;
    return (long)o;
  }
};

}  // namespace yt
