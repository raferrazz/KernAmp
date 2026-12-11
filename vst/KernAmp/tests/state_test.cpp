// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include <cmath>

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

static constexpr int32_t kMagic = 0x5A504832;  // "ZPH2"
static constexpr int kNumParams = 11;

struct Chunk {
  std::vector<uint8_t> b;
  void put(const void* p, size_t n) { const uint8_t* q = (const uint8_t*)p; b.insert(b.end(), q, q + n); }
  void putStr(const std::string& s) { int32_t n = (int32_t)s.size(); put(&n, 4); put(s.data(), n); }
  int get(void* p, size_t n, int pos) const {
    if (pos < 0 || pos + (int)n > (int)b.size()) return -1;
    memcpy(p, b.data() + pos, n); return pos + (int)n;
  }
  int getStr(std::string& s, int pos) const {
    int32_t n = 0; pos = get(&n, 4, pos); if (pos < 0) return -1;
    if (n < 0 || n > 4096 || pos + n > (int)b.size()) return -1;   // the hardened cap
    s.assign((const char*)b.data() + pos, n); return pos + n;
  }
};

static Chunk makeV4(const std::string& rig, const std::vector<std::pair<int,int>>& edits,
                    const double params[kNumParams]) {
  Chunk c; int32_t v = 4, n = (int32_t)edits.size();
  c.put(&kMagic, 4); c.put(&v, 4); c.putStr(rig); c.put(&n, 4);
  for (auto& e : edits) { int32_t a = e.first, w = e.second; c.put(&a, 4); c.put(&w, 4); }
  for (int i = 0; i < kNumParams; ++i) c.put(&params[i], 8);
  return c;
}

// the reader: returns fields by out-param; true = parsed (possibly clamped), pos = end
static bool parseV4(const Chunk& c, std::string& rig, std::vector<std::pair<int,int>>& edits,
                    double params[kNumParams]) {
  int32_t magic = 0, version = 0; int pos = c.get(&magic, 4, 0);
  if (pos < 0) return false;
  if (magic != kMagic) {
    // legacy: params only; the reader takes exactly the 9 the old layout had,
    // starting over at 0 (the magic probe consumed 4 bytes that were really the
    // first double's low half -- the 1-in-2^32 collision the format relies on)
    pos = 0;
    for (int p = 0; p < 9; ++p) { double v = 0; pos = c.get(&v, 8, pos); if (pos < 0) return false; }
    return true;
  }
  pos = c.get(&version, 4, pos); if (pos < 0) return false;
  if (version < 1 || version > 0xFFFF) version = 1;
  pos = c.getStr(rig, pos); if (pos < 0) return false;
  edits.clear();
  if (version >= 2) {
    int32_t count = 0; pos = c.get(&count, 4, pos); if (pos < 0) return false;
    if (count < 0 || count > 4096) return false;   // hostile: reject, not spin
    for (int32_t i = 0; i < count; ++i) {
      int32_t n = 0, v = 0; pos = c.get(&n, 4, pos); if (pos >= 0) pos = c.get(&v, 4, pos);
      if (pos < 0) return false; edits.push_back({n, v});
    }
  }
  const int npc = version >= 4 ? kNumParams : 10;
  for (int p = 0; p < npc; ++p) { double v = 0; pos = c.get(&v, 8, pos); if (pos < 0) return false;
    if (!(v == v) || v > 1e30 || v < -1e30) v = 0.0; params[p] = v; }
  return true;
}

static int gFail = 0;
static void check(bool ok, const char* what) { if (!ok) { printf("FAIL: %s\n", what); ++gFail; } }

int main() {
  double p0[kNumParams], p1[kNumParams];
  for (int i = 0; i < kNumParams; ++i) { p0[i] = 0.5 * i; p1[i] = 0; }
  std::string rig = "/rigs/6505 #2.kipr";
  std::vector<std::pair<int,int>> edits = {{1284, 9000}, {513, 700}, {1538, 1}};

  // 1. roundtrip
  Chunk c = makeV4(rig, edits, p0);
  std::string rig2; std::vector<std::pair<int,int>> e2;
  check(parseV4(c, rig2, e2, p1), "roundtrip parses");
  check(rig2 == rig && e2 == edits, "roundtrip fields");
  bool eq = true; for (int i = 0; i < kNumParams; ++i) eq &= p1[i] == p0[i];
  check(eq, "roundtrip params");

  // 2. truncation at EVERY offset: parse either fails or succeeds; must not hang/crash
  for (size_t cut = 0; cut < c.b.size(); ++cut) {
    Chunk t; t.b.assign(c.b.begin(), c.b.begin() + cut);
    parseV4(t, rig2, e2, p1);   // any outcome is fine; survival is the test
  }

  // 3. hostile counts: 2^31 edits / negative / oversize rig string
  { Chunk h; int32_t v = 4, big = 2147483647; h.put(&kMagic,4); h.put(&v,4);
    std::string bigRig(4096, 'x'); h.putStr(bigRig); h.put(&big, 4);
    std::string r2; std::vector<std::pair<int,int>> e2v;
    check(!parseV4(h, r2, e2v, p1), "2^31 edit count rejected");
  }
  { Chunk h; int32_t v = 4, neg = -5; h.put(&kMagic,4); h.put(&v,4);
    h.putStr(rig); h.put(&neg, 4);
    std::string r2; std::vector<std::pair<int,int>> e2v;
    check(!parseV4(h, r2, e2v, p1), "negative edit count rejected");
  }
  { // 3b. hostile rig-string lengths, rejected BEFORE any copy: 0x7FFFFFFF is the exact length
    //     that slips past IByteChunk::GetStr's own bound check (the signed pos+len wraps negative),
    //     and a negative length would make it return a position that points backwards. The plugin
    //     reader validates the length up front (same two caps); these chunks pin that contract.
    Chunk h; int32_t v = 4, big = 2147483647; h.put(&kMagic,4); h.put(&v,4); h.put(&big, 4);
    std::string r2; std::vector<std::pair<int,int>> e2v;
    check(!parseV4(h, r2, e2v, p1), "2^31-1 rig string length rejected");
  }
  { Chunk h; int32_t v = 4, neg = -1; h.put(&kMagic,4); h.put(&v,4); h.put(&neg, 4);
    std::string r2; std::vector<std::pair<int,int>> e2v;
    check(!parseV4(h, r2, e2v, p1), "negative rig string length rejected");
  }

  // 4. fuzz: 2000 random chunks, all sizes
  { std::mt19937 rng(42); std::uniform_int_distribution<int> db(0,255);
    for (int t = 0; t < 2000; ++t) {
      Chunk f; size_t n = rng() % 200;
      for (size_t i = 0; i < n; ++i) f.b.push_back((uint8_t)db(rng));
      std::string r2; std::vector<std::pair<int,int>> e2v;
      parseV4(f, r2, e2v, p1);
    }
  }

  // 5. legacy: 9 doubles, no magic (the old layout; doubles 1,2 start with 4 zero bytes)
  { Chunk l; double lp[9] = {1,2,3,4,5,6,7,8,9}; for (int i = 0; i < 9; ++i) l.put(&lp[i], 8);
    std::string r2; std::vector<std::pair<int,int>> e2v;
    check(parseV4(l, r2, e2v, p1), "legacy params-only chunk parses");
  }

  // 6. NaN param value is clamped to 0, not carried
  { double np[kNumParams]; for (int i = 0; i < kNumParams; ++i) np[i] = 1.0 * i;
    np[3] = (0.0/0.0);
    Chunk cn = makeV4(rig, edits, np);
    std::string r2; std::vector<std::pair<int,int>> e2v; double o[kNumParams] = {0};
    check(parseV4(cn, r2, e2v, o), "NaN chunk parses");
    check(o[3] == 0.0, "NaN param clamped to 0");
  }

  if (!gFail) { printf("state_test: all checks passed (roundtrip, %zu truncations, 2000 fuzz, hostile counts and lengths, legacy, NaN)\n", c.b.size()); return 0; }
  printf("state_test: %d FAILURES\n", gFail); return 1;
}
