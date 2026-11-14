#include "text/deva.h"

namespace deva {
namespace {

constexpr int NCONS = 48;      // 0..36 = U+0915..0939, 37..44 = U+0958..095F, 45 = U+0929, 46 = U+0931, 47 = U+0934
constexpr int NPLAIN = 37;
constexpr int RA = 0x930 - 0x915;
constexpr int YA = 0x92F - 0x915;
constexpr int VA = 0x935 - 0x915;
constexpr int NVOW = 21;       // 0 none, 1..17 signs, 18 halant (half form), 19 halant+ZWNJ, 20 halant+ZWJ
constexpr int V_PENDING = 18, V_ZWNJ = 19, V_ZWJ = 20;
constexpr int NMARK = 5;       // 0 none, 1..4

constexpr int NC3 = 7;         // third consonants of a three-consonant stack: RA YA VA MA SSA NA TA
constexpr uint32_t T0_COUNT = 20 * NMARK;                                   // 100
constexpr uint32_t T1_COUNT = 2u * NCONS * (NPLAIN + 1) * NVOW * NMARK;     // 383,040 (second consonant: plain only)
constexpr uint32_t T2_COUNT = (uint32_t)NCONS * NPLAIN * NC3 * NVOW;        // 261,072
constexpr uint32_t T1_OFF = T0_COUNT;
constexpr uint32_t T2_OFF = T0_COUNT + T1_COUNT;
static_assert(T0_COUNT + T1_COUNT + T2_COUNT == ATOM_COUNT, "atom count");
static_assert(ATOM_BASE + ATOM_COUNT < 0xE0000, "atoms stay in unassigned planes 4..13");

// Nukta forms: base consonant index -> nukta consonant index.
struct NuktaPair { uint8_t base, with; };
constexpr NuktaPair NUKTA[] = {{0, 37}, {1, 38}, {2, 39}, {7, 40}, {12, 41}, {13, 42}, {22, 43}, {26, 44},
                               {19, 45}, {27, 46}, {30, 47}};
constexpr uint8_t NUKTA_BASE_OF[NCONS - NPLAIN] = {0, 1, 2, 7, 12, 13, 22, 26, 19, 27, 30};

int cons_index(uint32_t cp) {
  if (cp >= 0x915 && cp <= 0x939) return (int)(cp - 0x915);
  if (cp >= 0x958 && cp <= 0x95F) return 37 + (int)(cp - 0x958);
  if (cp == 0x929) return 45;
  if (cp == 0x931) return 46;
  if (cp == 0x934) return 47;
  return -1;
}
uint32_t cons_plain_cp(int i) { return i < NPLAIN ? 0x915u + (uint32_t)i : 0x915u + NUKTA_BASE_OF[i - NPLAIN]; }

int nukta_of(int idx) {
  for (const NuktaPair& p : NUKTA)
    if (p.base == idx) return p.with;
  return -1;
}

// Independent vowels that can take a mark.
constexpr uint16_t INDEP[20] = {0x904, 0x905, 0x906, 0x907, 0x908, 0x909, 0x90A, 0x90B, 0x90C, 0x90D,
                                0x90E, 0x90F, 0x910, 0x911, 0x912, 0x913, 0x914, 0x960, 0x961, 0x972};
int indep_index(uint32_t cp) {
  for (int i = 0; i < 20; i++)
    if (INDEP[i] == cp) return i;
  return -1;
}

int vowel_index(uint32_t cp) {
  if (cp >= 0x93E && cp <= 0x94C) return (int)(cp - 0x93E) + 1;  // 1..15
  if (cp == 0x962) return 16;
  if (cp == 0x963) return 17;
  return 0;
}
uint32_t vowel_cp(int v) { return v <= 15 ? 0x93Eu + (uint32_t)(v - 1) : 0x962u + (uint32_t)(v - 16); }
int mark_index(uint32_t cp) { return cp >= 0x900 && cp <= 0x903 ? (int)(cp - 0x900) + 1 : 0; }
uint32_t mark_cp(int m) { return 0x900u + (uint32_t)(m - 1); }

enum Kind : uint8_t { K0, K1, K2 };
struct Atom {
  Kind kind = K1;
  bool reph = false;
  uint8_t c1 = 0, c2 = 0 /* index+1, 0 none */, c3 = 0 /* 0 none, 1..3 = RA, YA, VA */;
  uint8_t v = 0, m = 0;
  uint8_t ind = 0;  // K0
};

uint32_t encode(const Atom& a) {
  switch (a.kind) {
    case K0: return ATOM_BASE + (uint32_t)a.ind * NMARK + a.m;
    case K1: {
      uint32_t n = a.reph ? 1u : 0u;
      n = n * NCONS + a.c1;
      n = n * (NPLAIN + 1) + a.c2;
      n = n * NVOW + a.v;
      n = n * NMARK + a.m;
      return ATOM_BASE + T1_OFF + n;
    }
    case K2: {
      uint32_t n = a.c1;
      n = n * NPLAIN + (uint32_t)(a.c2 - 1);
      n = n * NC3 + (uint32_t)(a.c3 - 1);
      n = n * NVOW + a.v;
      return ATOM_BASE + T2_OFF + n;
    }
  }
  return 0;
}

bool decode(uint32_t cp, Atom* a) {
  if (!is_atom(cp)) return false;
  uint32_t n = cp - ATOM_BASE;
  *a = Atom();
  if (n < T1_OFF) {
    a->kind = K0;
    a->m = (uint8_t)(n % NMARK);
    a->ind = (uint8_t)(n / NMARK);
  } else if (n < T2_OFF) {
    n -= T1_OFF;
    a->kind = K1;
    a->m = (uint8_t)(n % NMARK);
    n /= NMARK;
    a->v = (uint8_t)(n % NVOW);
    n /= NVOW;
    a->c2 = (uint8_t)(n % (NPLAIN + 1));
    n /= (NPLAIN + 1);
    a->c1 = (uint8_t)(n % NCONS);
    a->reph = (n / NCONS) != 0;
  } else {
    n -= T2_OFF;
    a->kind = K2;
    a->v = (uint8_t)(n % NVOW);
    n /= NVOW;
    a->c3 = (uint8_t)(n % NC3 + 1);
    n /= NC3;
    a->c2 = (uint8_t)(n % NPLAIN + 1);
    a->c1 = (uint8_t)(n / NPLAIN);
  }
  return true;
}

// The left operand: an atom, or a raw consonant / independent vowel that starts a new atom.
bool left_atom(uint32_t cp, Atom* a) {
  if (decode(cp, a)) return true;
  *a = Atom();
  int c = cons_index(cp);
  if (c >= 0) {
    a->kind = K1;
    a->c1 = (uint8_t)c;
    return true;
  }
  int iv = indep_index(cp);
  if (iv >= 0) {
    a->kind = K0;
    a->ind = (uint8_t)iv;
    return true;
  }
  return false;
}

// 1-based index of a consonant in the third-consonant set, 0 when it is not in it.
constexpr uint8_t C3_SET[NC3] = {RA, YA, VA, 0x92E - 0x915, 0x937 - 0x915, 0x928 - 0x915, 0x924 - 0x915};
uint8_t c3_of(int cons) {
  for (int i = 0; i < NC3; i++)
    if (C3_SET[i] == cons) return (uint8_t)(i + 1);
  return 0;
}

}  // namespace

uint32_t fold(uint32_t left, uint32_t right) {
  if (!is_fold_candidate(left) || (right > 0x97F && right != 0x200C && right != 0x200D)) return 0;
  Atom a;
  if (!left_atom(left, &a)) return 0;
  if (right == 0x93C) {  // nukta: applies to the last consonant when it has a precomposed form
    if (a.kind != K1 || a.v != 0 || a.m != 0) return 0;
    if (a.c2) {
      return 0;  // second consonant: plain only (a nukta there is not folded)
    } else {
      int w = nukta_of(a.c1);
      if (w < 0) return 0;
      a.c1 = (uint8_t)w;
    }
    return encode(a);
  }
  if (right == 0x94D) {  // virama
    if (a.kind != K1 || a.v != 0 || a.m != 0) return 0;
    a.v = V_PENDING;
    return encode(a);
  }
  if (right == 0x200C || right == 0x200D) {
    if (a.kind == K0 || a.v != V_PENDING) return 0;
    a.v = right == 0x200C ? V_ZWNJ : V_ZWJ;
    return encode(a);
  }
  int rc = cons_index(right);
  if (rc >= 0) {
    if (a.v != V_PENDING || a.m != 0) return 0;
    if (a.kind == K1) {
      if (a.c2 == 0) {
        if (!a.reph && a.c1 == RA) {  // RA halant C at the start of a syllable: reph on C
          a.reph = true;
          a.c1 = (uint8_t)rc;
        } else {
          if (rc >= NPLAIN) return 0;  // a precomposed nukta consonant is not a plain second consonant
          a.c2 = (uint8_t)(rc + 1);
        }
        a.v = 0;
        return encode(a);
      }
      // Third consonant: only the set above, after two plain consonants.
      if (!a.reph && a.c2 - 1 < NPLAIN && c3_of(rc) != 0) {
        a.kind = K2;
        a.c3 = c3_of(rc);
        a.v = 0;
        return encode(a);
      }
    }
    return 0;
  }
  int vs = vowel_index(right);
  if (vs > 0) {
    if (a.kind == K0 || a.v != 0 || a.m != 0) return 0;
    a.v = (uint8_t)vs;
    return encode(a);
  }
  int mk = mark_index(right);
  if (mk > 0) {
    if (a.m != 0 || a.kind == K2 || (a.kind == K1 && a.v >= V_PENDING)) return 0;
    a.m = (uint8_t)mk;
    return encode(a);
  }
  return 0;
}

int unfold(uint32_t cp, uint32_t out[MAX_UNFOLD]) {
  Atom a;
  if (!decode(cp, &a)) return 0;
  int n = 0;
  auto cons = [&](int idx) {
    out[n++] = cons_plain_cp(idx);
    if (idx >= NPLAIN) out[n++] = 0x93C;
  };
  if (a.kind == K0) {
    out[n++] = INDEP[a.ind];
    if (a.m) out[n++] = mark_cp(a.m);
    return n;
  }
  if (a.reph) {
    out[n++] = 0x930;
    out[n++] = 0x94D;
  }
  cons(a.c1);
  if (a.c2) {
    out[n++] = 0x94D;
    cons(a.c2 - 1);
  }
  if (a.kind == K2) {
    out[n++] = 0x94D;
    out[n++] = 0x915u + C3_SET[a.c3 - 1];
  }
  if (a.v >= 1 && a.v <= 17) {
    out[n++] = vowel_cp(a.v);
  } else if (a.v >= V_PENDING) {
    out[n++] = 0x94D;
    if (a.v == V_ZWNJ) out[n++] = 0x200C;
    if (a.v == V_ZWJ) out[n++] = 0x200D;
  }
  if (a.m) out[n++] = mark_cp(a.m);
  return n;
}

int source_chars(uint32_t cp) {
  if (is_atom(cp)) {
    uint32_t tmp[MAX_UNFOLD];
    return unfold(cp, tmp);
  }
  return 1;
}

namespace {
size_t put_utf8(uint32_t cp, char* o) {
  if (cp < 0x80) { o[0] = (char)cp; return 1; }
  if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
  if (cp < 0x10000) {
    o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}
}  // namespace

size_t unfold_utf8(const char* in, size_t n, char* out, size_t cap) {
  size_t o = 0, i = 0;
  while (i < n) {
    const unsigned char c = (unsigned char)in[i];
    size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (i + len > n) len = n - i;
    uint32_t cp = len == 1 ? c : (len == 2 ? (c & 0x1Fu) : len == 3 ? (c & 0x0Fu) : (c & 0x07u));
    for (size_t k = 1; k < len; k++) cp = (cp << 6) | ((unsigned char)in[i + k] & 0x3F);
    if (len > 1 && is_atom(cp)) {
      uint32_t t[MAX_UNFOLD];
      const int m = unfold(cp, t);
      char tmp[MAX_UNFOLD * 3];
      size_t tn = 0;
      for (int k = 0; k < m; k++) tn += put_utf8(t[k], tmp + tn);
      if (o + tn > cap) break;
      for (size_t k = 0; k < tn; k++) out[o++] = tmp[k];
    } else {
      if (o + len > cap) break;
      for (size_t k = 0; k < len; k++) out[o++] = in[i + k];
    }
    i += len;
  }
  return o;
}

}  // namespace deva
