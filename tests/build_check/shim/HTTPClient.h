#pragma once
#include "WiFiClient.h"
class HTTPClient {
 public:
  bool begin(WiFiClient&, const char*) { return true; }
  bool begin(const char*) { return true; }
  void end() {}
  void useHTTP10(bool) {}
  int GET() { return 200; }
  int getSize() { return 0; }
  WiFiClient& getStream() { static WiFiClient c; return c; }
  void setTimeout(int) {}
};
