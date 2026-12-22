// Cloud pairing sync: the device's config is also editable on a web page (Cloudflare Pages +
// Pages Function + KV). A per-device pairing code separates users — nothing is private by
// design, so the code is the only key. The fetched document is the SAME config.json schema the
// firmware stores locally (schema 1).
//
//   PAIR screen shows:  PAIR: AB12CD   +  the site host
//   the page at https://<site>/ loads/saves  https://<site>/api/<code>
//   the device pulls it:  ConfigSync::fetch + Catalog::parse
//
// Merge rules (device-specific state wins when the cloud copy is empty):
//   - wifi credentials and the BT speaker pairing are preserved if the fetched copy has none
//   - the pairing identity itself (host/code/sync) is always preserved
#pragma once
#include <stdio.h>
#include <string.h>

#include "catalog.h"
#include "http_fetch.h"

namespace yt {

struct ConfigSync {
  // GET <host>/api/<code> -> body length, or -1. Body is NUL-terminated by HttpFetcher.
  static long fetch(const Catalog& cat, char* out, size_t max, uint32_t timeoutMs = 15000) {
    if (!cat.cloudHost[0] || !cat.cloudCode[0]) return -1;
    char url[176];
    snprintf(url, sizeof(url), "%s/api/%s", cat.cloudHost, cat.cloudCode);
    return HttpFetcher::get(url, out, max, timeoutMs);
  }

  // Reusable heap staging copy (Catalog is ~47 KB - never on the 8 KB loop stack).
  static Catalog& stage() {
    static Catalog* p = new Catalog();
    return *p;
  }

  // Parse a fetched body and merge it into `cat`. Returns the new rev (>=0) or -1 on error.
  static int apply(Catalog& cat, const char* body, size_t len) {
    Catalog& fresh = stage();
    if (!fresh.parse(body, len)) return -1;

    // identity survives sync
    char host[65], code[9];
    memcpy(host, cat.cloudHost, sizeof(host));
    memcpy(code, cat.cloudCode, sizeof(code));
    bool sync = cat.cloudSync;
    // device-specific state survives when the cloud copy left it empty
    if (!fresh.wifiSsid[0]) {
      strcpy(fresh.wifiSsid, cat.wifiSsid);
      strcpy(fresh.wifiPass, cat.wifiPass);
    }
    if (!fresh.btMac[0]) {
      strcpy(fresh.btMac, cat.btMac);
      strcpy(fresh.btName, cat.btName);
      fresh.btAuto = cat.btAuto;
    }
    memcpy(fresh.cloudHost, host, sizeof(host));
    memcpy(fresh.cloudCode, code, sizeof(code));
    fresh.cloudSync = sync || fresh.cloudSync;

    cat = fresh;
    return (int)cat.cloudRev;
  }
};

}  // namespace yt
