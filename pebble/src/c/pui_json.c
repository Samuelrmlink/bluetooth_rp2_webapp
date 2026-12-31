#include "pui_proto.h"
#include "pui_graph.h"
#include <stdio.h>
#include <string.h>

/* ---- FNV-1a 32-bit Hash ---- */
uint32_t pui_fnv1a(const void *data, size_t len) {
  const uint8_t *p = (const uint8_t *)data;
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < len; i++) {
    h ^= (uint32_t)p[i];
    h *= 16777619u;
  }
  return h;
}

uint32_t pui_fnv1a_str(const char *s) {
  if (!s) return 0;
  return pui_fnv1a(s, strlen(s));
}

/* ---- Zero-Malloc Base64 Decoder ---- */
static int b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

int pui_base64_decode(const char *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
  if (!src || !dst) return -1;
  uint32_t buf = 0;
  int bits = 0;
  size_t out = 0;
  for (size_t i = 0; i < src_len; i++) {
    unsigned char c = (unsigned char)src[i];
    if (c == '=' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (c == '=') break;
      continue;
    }
    int v = b64_val(c);
    if (v < 0) return -1;
    buf = (buf << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (out >= dst_cap) return -1;
      dst[out++] = (uint8_t)((buf >> bits) & 0xFFu);
    }
  }
  return (int)out;
}

/* ---- Color Parser ---- */
static int hex_nib(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool streq_ci(const char *a, size_t alen, const char *b) {
  size_t blen = strlen(b);
  if (alen != blen) return false;
  for (size_t i = 0; i < alen; i++) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

uint8_t pui_parse_color(const char *s, size_t len) {
  if (!s || len == 0) return PUI_COLOR_CLEAR;
  /* Strip optional quotes */
  if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
    s++;
    len -= 2;
  }
  if (len == 0) return PUI_COLOR_CLEAR;

  /* #RRGGBB hex */
  if (s[0] == '#' && len == 7) {
    int r1 = hex_nib(s[1]), r0 = hex_nib(s[2]);
    int g1 = hex_nib(s[3]), g0 = hex_nib(s[4]);
    int b1 = hex_nib(s[5]), b0 = hex_nib(s[6]);
    if (r1 >= 0 && r0 >= 0 && g1 >= 0 && g0 >= 0 && b1 >= 0 && b0 >= 0) {
      uint8_t r = (uint8_t)((r1 << 4) | r0);
      uint8_t g = (uint8_t)((g1 << 4) | g0);
      uint8_t b = (uint8_t)((b1 << 4) | b0);
      return (uint8_t)(0xC0u | ((r >> 6) << 4) | ((g >> 6) << 2) | (b >> 6));
    }
  }

  /* Decimal integer GColor8 */
  if (s[0] >= '0' && s[0] <= '9') {
    uint32_t v = 0;
    for (size_t i = 0; i < len && s[i] >= '0' && s[i] <= '9'; i++) {
      v = v * 10u + (uint32_t)(s[i] - '0');
    }
    return (uint8_t)(v & 0xFFu);
  }

  /* Named palette (flat char array avoids PIE pointer relocations in .data) */
  static const struct { char name[10]; uint8_t col; } k_pal[] = {
    { "black",     PUI_COLOR_BLACK },
    { "white",     PUI_COLOR_WHITE },
    { "red",       PUI_COLOR_RED },
    { "green",     PUI_COLOR_GREEN },
    { "blue",      PUI_COLOR_BLUE },
    { "cyan",      PUI_COLOR_CYAN },
    { "yellow",    PUI_COLOR_YELLOW },
    { "orange",    PUI_COLOR_ORANGE },
    { "amber",     PUI_COLOR_ORANGE },
    { "gray",      PUI_COLOR_LIGHT_GRAY },
    { "lightgray", PUI_COLOR_LIGHT_GRAY },
    { "darkgray",  PUI_COLOR_DARK_GRAY },
    { "cobalt",    PUI_COLOR_COBALT },
    { "oxford",    PUI_COLOR_OXFORD },
    { "purple",    PUI_COLOR_PURPLE },
    { "magenta",   PUI_COLOR_MAGENTA },
  };
  for (size_t i = 0; i < sizeof(k_pal) / sizeof(k_pal[0]); i++) {
    if (streq_ci(s, len, k_pal[i].name)) return k_pal[i].col;
  }
  return PUI_COLOR_CLEAR;
}

/* ---- Streaming Zero-Malloc JSON Scanner ---- */
static size_t skip_ws(const char *s, size_t len, size_t pos) {
  while (pos < len) {
    char c = s[pos];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') pos++;
    else break;
  }
  return pos;
}

static size_t skip_string(const char *s, size_t len, size_t pos) {
  if (pos >= len || s[pos] != '"') return pos;
  pos++;
  while (pos < len) {
    char c = s[pos++];
    if (c == '\\') {
      if (pos < len) pos++;
    } else if (c == '"') {
      return pos;
    }
  }
  return len;
}

static size_t scan_value(const char *s, size_t len, size_t pos, pui_jval_t *out) {
  pos = skip_ws(s, len, pos);
  if (pos >= len) {
    if (out) memset(out, 0, sizeof(*out));
    return len;
  }
  char c = s[pos];
  size_t start = pos;
  uint8_t type = PUI_J_NONE;

  if (c == '"') {
    type = PUI_J_STR;
    pos = skip_string(s, len, pos);
  } else if (c == '{' || c == '[') {
    type = (c == '{') ? PUI_J_OBJ : PUI_J_ARR;
    int depth = 0;
    while (pos < len) {
      char ch = s[pos];
      if (ch == '"') {
        pos = skip_string(s, len, pos);
        continue;
      }
      if (ch == '{' || ch == '[') depth++;
      else if (ch == '}' || ch == ']') {
        depth--;
        pos++;
        if (depth <= 0) break;
        continue;
      }
      pos++;
    }
  } else if (c == 't' && pos + 4 <= len && memcmp(s + pos, "true", 4) == 0) {
    type = PUI_J_BOOL;
    pos += 4;
  } else if (c == 'f' && pos + 5 <= len && memcmp(s + pos, "false", 5) == 0) {
    type = PUI_J_BOOL;
    pos += 5;
  } else if (c == 'n' && pos + 4 <= len && memcmp(s + pos, "null", 4) == 0) {
    type = PUI_J_NULL;
    pos += 4;
  } else {
    type = PUI_J_NUM;
    while (pos < len) {
      char ch = s[pos];
      if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' ||
          ch == '\r' || ch == '\n') {
        break;
      }
      pos++;
    }
  }

  if (out) {
    out->p = s + start;
    out->len = pos - start;
    out->type = type;
  }
  return pos;
}

bool pui_json_val_str(const pui_jval_t *v, char *dst, size_t cap) {
  if (!v || !dst || cap == 0 || v->type != PUI_J_STR || v->len < 2) {
    if (dst && cap > 0) dst[0] = '\0';
    return false;
  }
  const char *p = v->p + 1;
  size_t slen = v->len - 2;
  size_t i = 0, o = 0;
  while (i < slen && o + 1 < cap) {
    char c = p[i++];
    if (c == '\\' && i < slen) {
      char e = p[i++];
      switch (e) {
        case 'n':  dst[o++] = '\n'; break;
        case 't':  dst[o++] = ' ';  break;
        case 'r':  break;
        case '"':  dst[o++] = '"';  break;
        case '\\': dst[o++] = '\\'; break;
        case '/':  dst[o++] = '/';  break;
        default:   dst[o++] = e;    break;
      }
    } else {
      dst[o++] = c;
    }
  }
  dst[o] = '\0';
  return true;
}

bool pui_json_val_int(const pui_jval_t *v, int32_t *out) {
  if (!v || !out || (v->type != PUI_J_NUM && v->type != PUI_J_BOOL) || v->len == 0) {
    return false;
  }
  if (v->type == PUI_J_BOOL) {
    *out = (v->p[0] == 't') ? 1 : 0;
    return true;
  }
  size_t i = 0;
  bool neg = false;
  if (v->p[0] == '-') { neg = true; i = 1; }
  else if (v->p[0] == '+') { i = 1; }
  if (i >= v->len || v->p[i] < '0' || v->p[i] > '9') return false;
  int32_t acc = 0;
  while (i < v->len && v->p[i] >= '0' && v->p[i] <= '9') {
    acc = acc * 10 + (int32_t)(v->p[i] - '0');
    i++;
  }
  *out = neg ? -acc : acc;
  return true;
}

bool pui_json_val_uint(const pui_jval_t *v, uint32_t *out) {
  if (!v || !out || v->type != PUI_J_NUM || v->len == 0) return false;
  size_t i = 0;
  if (v->p[0] < '0' || v->p[0] > '9') return false;
  uint32_t acc = 0;
  while (i < v->len && v->p[i] >= '0' && v->p[i] <= '9') {
    acc = acc * 10u + (uint32_t)(v->p[i] - '0');
    i++;
  }
  *out = acc;
  return true;
}

bool pui_json_get(const char *obj, size_t obj_len, const char *key, pui_jval_t *out) {
  if (!obj || !key || !out || obj_len < 2) return false;
  size_t key_len = strlen(key);
  size_t pos = skip_ws(obj, obj_len, 0);
  if (pos >= obj_len || obj[pos] != '{') return false;
  pos++;

  while (pos < obj_len) {
    pos = skip_ws(obj, obj_len, pos);
    if (pos >= obj_len || obj[pos] == '}') return false;
    if (obj[pos] == ',') { pos++; continue; }
    if (obj[pos] != '"') return false;

    size_t kstart = pos + 1;
    size_t kend = skip_string(obj, obj_len, pos);
    if (kend <= kstart) return false;
    size_t klen = (kend - 1) - kstart;
    bool match = (klen == key_len && memcmp(obj + kstart, key, key_len) == 0);

    pos = skip_ws(obj, obj_len, kend);
    if (pos >= obj_len || obj[pos] != ':') return false;
    pos++;

    pui_jval_t val;
    pos = scan_value(obj, obj_len, pos, &val);
    if (match) {
      *out = val;
      return true;
    }
  }
  return false;
}

#if defined(__GNUC__)
#define PUI_NOINLINE __attribute__((noinline))
#else
#define PUI_NOINLINE
#endif

PUI_NOINLINE bool pui_json_get_str(const char *obj, size_t obj_len, const char *key, char *dst, size_t cap) {
  pui_jval_t v;
  if (!pui_json_get(obj, obj_len, key, &v)) return false;
  return pui_json_val_str(&v, dst, cap);
}

PUI_NOINLINE bool pui_json_get_int(const char *obj, size_t obj_len, const char *key, int32_t *out) {
  pui_jval_t v;
  if (!pui_json_get(obj, obj_len, key, &v)) return false;
  return pui_json_val_int(&v, out);
}

PUI_NOINLINE bool pui_json_get_uint(const char *obj, size_t obj_len, const char *key, uint32_t *out) {
  pui_jval_t v;
  if (!pui_json_get(obj, obj_len, key, &v)) return false;
  return pui_json_val_uint(&v, out);
}

PUI_NOINLINE bool pui_json_get_bool(const char *obj, size_t obj_len, const char *key, bool *out) {
  pui_jval_t v;
  if (!pui_json_get(obj, obj_len, key, &v)) return false;
  if (v.type == PUI_J_BOOL) {
    *out = (v.p[0] == 't');
    return true;
  }
  if (v.type == PUI_J_NUM) {
    int32_t n = 0;
    if (pui_json_val_int(&v, &n)) {
      *out = (n != 0);
      return true;
    }
  }
  return false;
}

PUI_NOINLINE bool pui_json_get_color(const char *obj, size_t obj_len, const char *key, uint8_t *out) {
  pui_jval_t v;
  if (!pui_json_get(obj, obj_len, key, &v)) return false;
  if (v.type == PUI_J_NUM || v.type == PUI_J_STR) {
    *out = pui_parse_color(v.p, v.len);
    return true;
  }
  return false;
}

bool pui_json_arr_next(const char *arr, size_t arr_len, size_t *cursor, pui_jval_t *out) {
  if (!arr || !cursor || !out || arr_len < 2) return false;
  size_t pos = *cursor;
  if (pos == 0) {
    pos = skip_ws(arr, arr_len, 0);
    if (pos >= arr_len || arr[pos] != '[') return false;
    pos++;
  }
  pos = skip_ws(arr, arr_len, pos);
  if (pos < arr_len && arr[pos] == ',') {
    pos++;
    pos = skip_ws(arr, arr_len, pos);
  }
  if (pos >= arr_len || arr[pos] == ']') {
    *cursor = arr_len;
    return false;
  }
  pos = scan_value(arr, arr_len, pos, out);
  *cursor = pos;
  return (out->type != PUI_J_NONE);
}

static uint8_t parse_dash_val(const pui_jval_t *v, uint8_t def_dash);

uint8_t pui_json_get_dash(const char *obj, size_t obj_len, const char *key, uint8_t def_dash) {
  pui_jval_t v;
  if (!pui_json_get(obj, obj_len, key, &v)) return def_dash;
  return parse_dash_val(&v, def_dash);
}

uint8_t pui_graph_quantize_y(int32_t val, int32_t y_min, int32_t y_max) {
  if (y_max <= y_min) return 128;
  if (val <= y_min) return 0;
  if (val >= y_max) return 255;
  uint32_t diff = (uint32_t)(val - y_min);
  uint32_t den = (uint32_t)(y_max - y_min);
  while (den > 0x00FFFFFFu) {
    diff >>= 8;
    den >>= 8;
  }
  uint32_t q = (diff * 255u + den / 2u) / den;
  return (uint8_t)(q > 255u ? 255u : q);
}

/* Helper: read a JSON string OR integer into a short string buffer */
static PUI_NOINLINE bool json_get_id_str(const char *obj, size_t len, const char *key, char *dst, size_t cap) {
  pui_jval_t v;
  if (!pui_json_get(obj, len, key, &v)) return false;
  if (v.type == PUI_J_STR) return pui_json_val_str(&v, dst, cap);
  if (v.type == PUI_J_NUM) {
    int32_t n = 0;
    if (pui_json_val_int(&v, &n)) {
      snprintf(dst, cap, "%ld", (long)n);
      return true;
    }
  }
  return false;
}

/* Helper: parse canonical "icon" (0=none, 1..255=builtin, >=256=custom hash) or "ic"/"ih" */
static void parse_icon_fields(const char *obj, size_t len, uint8_t *icon_id, uint32_t *icon_hash) {
  int32_t ic = 0;
  if (pui_json_get_int(obj, len, "ic", &ic) && ic > 0 && ic <= 24) {
    *icon_id = (uint8_t)ic;
  }
  pui_json_get_uint(obj, len, "ih", icon_hash);
  uint32_t icon_u = 0;
  if (pui_json_get_uint(obj, len, "icon", &icon_u) && icon_u > 0) {
    if (icon_u <= 255u) {
      *icon_id = (uint8_t)(icon_u <= 24u ? icon_u : ((icon_u - 1u) % 24u + 1u));
    } else {
      *icon_hash = icon_u;
    }
  }
}

/* Compact JSON lookup helpers (saves code size across parsers) */
static PUI_NOINLINE bool json_get_str2(const char *o, size_t l, const char *k1, const char *k2, char *d, size_t cap) {
  return pui_json_get_str(o, l, k1, d, cap) || pui_json_get_str(o, l, k2, d, cap);
}

static PUI_NOINLINE bool json_get_int2(const char *o, size_t l, const char *k1, const char *k2, int32_t *out) {
  return pui_json_get_int(o, l, k1, out) || pui_json_get_int(o, l, k2, out);
}

static PUI_NOINLINE bool json_get_color2(const char *o, size_t l, const char *k1, const char *k2, uint8_t *out) {
  return pui_json_get_color(o, l, k1, out) || pui_json_get_color(o, l, k2, out);
}

static PUI_NOINLINE uint8_t json_arr_unpack(const pui_jval_t *arr, pui_jval_t *out, uint8_t max_n) {
  size_t cur = 0;
  uint8_t n = 0;
  while (n < max_n && pui_json_arr_next(arr->p, arr->len, &cur, &out[n])) n++;
  return n;
}

static PUI_NOINLINE int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
  return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static PUI_NOINLINE bool json_get_t(const char *obj, size_t len, const char *key,
                                    uint8_t want_ty, pui_jval_t *out) {
  return pui_json_get(obj, len, key, out) && out->type == want_ty;
}

static PUI_NOINLINE bool json_get_arr2(const char *obj, size_t len, const char *k1, const char *k2,
                                       pui_jval_t *out) {
  return json_get_t(obj, len, k1, PUI_J_ARR, out) || json_get_t(obj, len, k2, PUI_J_ARR, out);
}

enum {
  JF_STR = 0, JF_I32 = 1, JF_U32 = 2, JF_BOOL = 3,
  JF_COL = 4, JF_DEC = 5, JF_ID = 6, JF_U8 = 7, JF_FLAG = 8
};
typedef struct {
  char     key[8];
  uint16_t off;
  uint8_t  cap;
  uint8_t  kind;
} jfield_t;

static PUI_NOINLINE bool json_parse_fields(const char *obj, size_t len, void *base,
                                           const jfield_t *fs, uint8_t n) {
  bool any = false;
  uint8_t *b = (uint8_t *)base;
  for (uint8_t i = 0; i < n; i++) {
    void *p = b + fs[i].off;
    bool ok = false;
    switch (fs[i].kind) {
      case JF_STR:  ok = pui_json_get_str(obj, len, fs[i].key, (char *)p, fs[i].cap); break;
      case JF_I32:  ok = pui_json_get_int(obj, len, fs[i].key, (int32_t *)p); break;
      case JF_U32:  ok = pui_json_get_uint(obj, len, fs[i].key, (uint32_t *)p); break;
      case JF_BOOL: ok = pui_json_get_bool(obj, len, fs[i].key, (bool *)p); break;
      case JF_COL:  ok = pui_json_get_color(obj, len, fs[i].key, (uint8_t *)p); break;
      case JF_DEC: {
        int32_t d = 0;
        ok = pui_json_get_int(obj, len, fs[i].key, &d);
        if (ok) *(uint8_t *)p = (uint8_t)clamp_i32(d, 0, 2);
        break;
      }
      case JF_ID:   ok = json_get_id_str(obj, len, fs[i].key, (char *)p, fs[i].cap); break;
      case JF_U8: {
        int32_t d = 0;
        ok = pui_json_get_int(obj, len, fs[i].key, &d);
        if (ok) *(uint8_t *)p = (uint8_t)d;
        break;
      }
      case JF_FLAG: {
        bool bv = false;
        ok = pui_json_get_bool(obj, len, fs[i].key, &bv);
        if (ok && bv) *(uint8_t *)p |= fs[i].cap;
        break;
      }
      default: break;
    }
    if (ok) any = true;
  }
  return any;
}

static PUI_NOINLINE uint8_t json_tup_next(const pui_jval_t *arr, size_t *cur,
                                          pui_jval_t *v, uint8_t max_n) {
  pui_jval_t tup;
  while (pui_json_arr_next(arr->p, arr->len, cur, &tup)) {
    if (tup.type == PUI_J_ARR) return json_arr_unpack(&tup, v, max_n);
  }
  return 0;
}

static PUI_NOINLINE bool jval_i32_in(const pui_jval_t *v, int32_t lo, int32_t hi, int32_t *out) {
  int32_t x = 0;
  if (!pui_json_val_int(v, &x) || x < lo || x > hi) return false;
  *out = x;
  return true;
}

static PUI_NOINLINE bool val_color(const pui_jval_t *v, uint8_t *out) {
  if (v->type != PUI_J_NUM && v->type != PUI_J_STR) return false;
  *out = pui_parse_color(v->p, v->len);
  return true;
}

static PUI_NOINLINE bool tup_str(const pui_jval_t *v, uint8_t nv, uint8_t idx, char *dst, size_t cap) {
  return idx < nv && v[idx].type == PUI_J_STR && pui_json_val_str(&v[idx], dst, cap);
}

static PUI_NOINLINE bool tup_num_col(const pui_jval_t *v, uint8_t nv, uint8_t idx, uint8_t *dst) {
  if (idx >= nv || v[idx].type != PUI_J_NUM) return false;
  *dst = pui_parse_color(v[idx].p, v[idx].len);
  return true;
}

/* Shared scratch decode buffer for graph point arrays */
static uint8_t s_tmp_gpts[PUI_GRAPH_MAX_PTS];

static PUI_NOINLINE int decode_g_tup(const pui_jval_t *v, uint8_t nv, int32_t max_si,
                                     int32_t *si_out, int32_t *repl_out) {
  int32_t si = 0, repl = 0;
  if (nv < 3 || !jval_i32_in(&v[1], 0, max_si, &si) || v[2].type != PUI_J_STR || v[2].len < 2) return -1;
  if (nv >= 4) pui_json_val_int(&v[3], &repl);
  int n = pui_base64_decode(v[2].p + 1, v[2].len - 2, s_tmp_gpts, PUI_GRAPH_MAX_PTS);
  if (n < 0) return -1;
  *si_out = si;
  *repl_out = repl;
  return n;
}

static PUI_NOINLINE bool parse_i32_pair(const char *obj, size_t len, const char *key,
                                        int32_t *a, int32_t *b) {
  pui_jval_t v;
  if (!json_get_t(obj, len, key, PUI_J_ARR, &v)) return false;
  pui_jval_t e[2];
  if (json_arr_unpack(&v, e, 2) < 2) return false;
  int32_t va = 0, vb = 0;
  if (!pui_json_val_int(&e[0], &va) || !pui_json_val_int(&e[1], &vb)) return false;
  *a = va;
  *b = vb;
  return true;
}

static __attribute__((noinline)) uint8_t parse_dash_val(const pui_jval_t *v, uint8_t def_dash) {
  if (!v) return def_dash;
  if (v->type == PUI_J_NUM) {
    uint32_t u = 0;
    if (pui_json_val_uint(v, &u)) return (uint8_t)(u & 0xFFu);
  } else if (v->type == PUI_J_ARR) {
    pui_jval_t e[2];
    uint8_t ne = json_arr_unpack(v, e, 2);
    int32_t on_px = 4, gap_px = 2;
    if (ne >= 1) {
      pui_json_val_int(&e[0], &on_px);
      if (ne >= 2) pui_json_val_int(&e[1], &gap_px);
      else gap_px = on_px;
      if (on_px < 0) on_px = 0;
      if (gap_px < 0) gap_px = 0;
      return pui_dash_pack((uint8_t)on_px, (uint8_t)gap_px);
    }
  }
  return def_dash;
}

static void val_to_id(const pui_jval_t *v, int32_t *num_out, char *dst, size_t cap) {
  int32_t n = -1;
  if (v->type == PUI_J_NUM && pui_json_val_int(v, &n)) {
    snprintf(dst, cap, "%ld", (long)n);
  } else {
    pui_json_val_str(v, dst, cap);
  }
  if (num_out) *num_out = n;
}

static pui_elem_t *find_canvas_elem(pui_canvas_t *c, const char *eid) {
  for (uint8_t i = 0; i < c->elem_count; i++) {
    if (strcmp(c->elems[i].id, eid) == 0) return &c->elems[i];
  }
  return NULL;
}

static PUI_NOINLINE pui_elem_t *find_scr_elem(bool scr_ok, pui_screen_t *scr,
                                              const pui_jval_t *idv, int32_t *num_out) {
  char eid[16] = {0};
  val_to_id(idv, num_out, eid, sizeof(eid));
  if (!scr_ok || scr->kind != PUI_KIND_CANVAS) return NULL;
  return find_canvas_elem(&scr->u.canvas, eid);
}

static PUI_NOINLINE void copy_str(char *dst, size_t cap, const char *src) {
  if (!dst || cap == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

static void format_widget_id(char *dst, size_t cap, const char *mod, const char *wid) {
  if (strlen(mod) + 1u + strlen(wid) < cap) {
    snprintf(dst, cap, "%s/%s", mod, wid);
  } else {
    snprintf(dst, cap, "%.8s/%.10s", mod, wid);
  }
}

static void parse_series_meta(const char *obj, size_t len, uint8_t *style, uint8_t *dash,
                              uint8_t *fill, uint8_t *color, uint8_t *fill_color) {
  *color = PUI_COLOR_CYAN;
  *dash = pui_dash_pack(4, 2);
  int32_t st = 1, fl = 0;
  *style = pui_json_get_int(obj, len, "st", &st) ? (uint8_t)clamp_i32(st, 1, 8) : PUI_GST_SOLID_1;
  *dash = pui_json_get_dash(obj, len, "d", *dash);
  json_get_int2(obj, len, "f", "fill", &fl);
  *fill = (uint8_t)clamp_i32(fl, 0, 5);
  pui_json_get_color(obj, len, "c", color);
  if (!pui_json_get_color(obj, len, "fc", fill_color)) {
    *fill_color = *color;
  }
}

static void push_pts_u8(uint8_t *dst, uint8_t *count_io, uint8_t cap,
                        const uint8_t *src, int n, bool replace) {
  if (n <= 0) {
    if (replace) *count_io = 0;
    return;
  }
  if (replace || *count_io == 0) {
    int take = n > (int)cap ? (int)cap : n;
    memcpy(dst, src + (n - take), (size_t)take);
    *count_io = (uint8_t)take;
    return;
  }
  uint8_t c = *count_io;
  for (int k = 0; k < n; k++) {
    if (c < cap) {
      dst[c++] = src[k];
    } else {
      memmove(dst, dst + 1, (size_t)(cap - 1));
      dst[cap - 1] = src[k];
    }
  }
  *count_io = c;
}

/* ---- Graph Parser ---- */
static void parse_series_points(const char *obj, size_t len, pui_graph_series_t *s) {
  pui_jval_t v;
  if (json_get_t(obj, len, "p64", PUI_J_STR, &v) && v.len >= 2) {
    int n = pui_base64_decode(v.p + 1, v.len - 2, s->pts, PUI_GRAPH_MAX_PTS);
    s->count = (n > 0) ? (uint8_t)n : 0;
    return;
  }
  if (json_get_t(obj, len, "p", PUI_J_ARR, &v)) {
    size_t cur = 0;
    pui_jval_t it;
    uint8_t n = 0;
    while (n < PUI_GRAPH_MAX_PTS && pui_json_arr_next(v.p, v.len, &cur, &it)) {
      int32_t pv = 0;
      if (pui_json_val_int(&it, &pv)) s->pts[n++] = (uint8_t)clamp_i32(pv, 0, 255);
    }
    s->count = n;
  }
}

static void parse_ylines_arr(const char *arr, size_t len, pui_graph_t *g) {
  size_t cur = 0;
  pui_jval_t it;
  g->yline_count = 0;
  while (g->yline_count < PUI_GRAPH_MAX_YLINES &&
         pui_json_arr_next(arr, len, &cur, &it)) {
    if (it.type != PUI_J_OBJ) continue;
    pui_graph_yline_t *yl = &g->ylines[g->yline_count];
    memset(yl, 0, sizeof(*yl));
    yl->color = PUI_COLOR_LIGHT_GRAY;
    yl->dash = pui_dash_pack(3, 2);

    int32_t tmp = 0;
    if (pui_json_get_int(it.p, it.len, "y", &tmp)) {
      yl->y_norm = (uint8_t)clamp_i32(tmp, 0, 255);
      yl->has_val = false;
    } else if (pui_json_get_int(it.p, it.len, "v", &tmp)) {
      yl->val = tmp;
      yl->has_val = true;
      yl->y_norm = pui_graph_quantize_y(tmp, g->y_min, g->y_max);
    }
    static const jfield_t k_ylf[] = {
      { "c",     offsetof(pui_graph_yline_t, color),       0,                 JF_COL  },
      { "label", offsetof(pui_graph_yline_t, label),       sizeof(yl->label), JF_STR  },
      { "lbl",   offsetof(pui_graph_yline_t, label),       sizeof(yl->label), JF_STR  },
      { "l",     offsetof(pui_graph_yline_t, label),       sizeof(yl->label), JF_STR  },
      { "r",     offsetof(pui_graph_yline_t, align_right), 0,                 JF_BOOL },
      { "ax",    offsetof(pui_graph_yline_t, align_right), 0,                 JF_BOOL },
    };
    json_parse_fields(it.p, it.len, yl, k_ylf, 6);
    int32_t yst = 3;
    if (pui_json_get_int(it.p, it.len, "st", &yst)) {
      if (yst == 1 || yst == 2) yl->dash = 0;
      else if (yst == 4) yl->dash = pui_dash_pack(1, 2);
    }
    yl->dash = pui_json_get_dash(it.p, it.len, "d", yl->dash);
    g->yline_count++;
  }
}

bool pui_parse_graph(const char *json, size_t len, pui_graph_t *out) {
  if (!json || !out || len < 2) return false;
  memset(out, 0, sizeof(*out));
  out->box.h_pct = 45;
  out->bg_color = PUI_COLOR_BLACK;
  out->border_color = PUI_COLOR_DARK_GRAY;
  out->grid_color = PUI_COLOR_DARK_GRAY;
  out->grid_dash = pui_dash_pack(1, 3);
  out->grid_nx = 4;
  out->grid_ny = 3;
  out->y_min = 0;
  out->y_max = 100;
  out->series_mask = 0x1Fu;
  out->view_count = 0;
  out->pan_offset = 0;
  out->buf_end_age = 0;
  out->total_hist = 0;
  out->stride = 1;

  static const jfield_t k_gf[] = {
    { "nav",    offsetof(pui_graph_t, nav_enabled),  0,                        JF_BOOL },
    { "tot",    offsetof(pui_graph_t, total_hist),   0,                        JF_U32  },
    { "gage",   offsetof(pui_graph_t, buf_end_age),  0,                        JF_U32  },
    { "dt",     offsetof(pui_graph_t, sample_ms),    0,                        JF_U32  },
    { "opt",    offsetof(pui_graph_t, opt_path),     sizeof(out->opt_path),    JF_STR  },
    { "bg",     offsetof(pui_graph_t, bg_color),     0,                        JF_COL  },
    { "bc",     offsetof(pui_graph_t, border_color), 0,                        JF_COL  },
    { "ymin",   offsetof(pui_graph_t, y_min),        0,                        JF_I32  },
    { "ymax",   offsetof(pui_graph_t, y_max),        0,                        JF_I32  },
    { "sep_y",  offsetof(pui_graph_t, sep_y),        0,                        JF_BOOL },
    { "y_dec",  offsetof(pui_graph_t, y_dec),        0,                        JF_DEC  },
    { "y_unit", offsetof(pui_graph_t, y_unit),       sizeof(out->y_unit),      JF_STR  },
    { "y_min",  offsetof(pui_graph_t, y_min_lbl),    sizeof(out->y_min_lbl),   JF_STR  },
    { "y_max",  offsetof(pui_graph_t, y_max_lbl),    sizeof(out->y_max_lbl),   JF_STR  },
    { "xl",     offsetof(pui_graph_t, xl),           sizeof(out->xl),          JF_STR  },
    { "xr",     offsetof(pui_graph_t, xr),           sizeof(out->xr),          JF_STR  },
  };
  json_parse_fields(json, len, out, k_gf, (uint8_t)(sizeof(k_gf) / sizeof(k_gf[0])));

  int32_t nav_i = 0;
  if (pui_json_get_int(json, len, "view", &nav_i) && nav_i > 0) {
    out->view_count = (uint8_t)clamp_i32(nav_i, 8, PUI_GRAPH_MAX_PTS);
  }
  if (pui_json_get_int(json, len, "mask", &nav_i)) {
    out->series_mask = (uint8_t)(nav_i & 0x1F);
  }
  uint32_t u32_tmp = 0;
  if (pui_json_get_uint(json, len, "gstr", &u32_tmp) && u32_tmp >= 1u && u32_tmp <= 3600u) {
    out->stride = (uint16_t)u32_tmp;
  }

  pui_jval_t v;
  if (json_get_t(json, len, "box", PUI_J_OBJ, &v)) {
    int32_t tmp = 0;
    if (pui_json_get_int(v.p, v.len, "h_pct", &tmp)) {
      out->box.h_pct = (uint8_t)clamp_i32(tmp, 10, 100);
      out->box.use_rect = false;
    }
    int32_t b4[4] = {0, 0, 0, 0};
    static const char k_bk[4][2] = { "x", "y", "w", "h" };
    bool ok_wh = true;
    for (int i = 0; i < 4; i++) {
      bool got = pui_json_get_int(v.p, v.len, k_bk[i], &b4[i]);
      if (i >= 2 && !got) ok_wh = false;
      b4[i] = clamp_i32(b4[i], 0, 1000);
    }
    if (ok_wh) {
      out->box.x = (uint16_t)b4[0]; out->box.y = (uint16_t)b4[1];
      out->box.w = (uint16_t)b4[2]; out->box.h = (uint16_t)b4[3];
      out->box.use_rect = true;
    }
  }

  bool has_y_pair = parse_i32_pair(json, len, "y", &out->y_min, &out->y_max);
  bool has_q_pair = parse_i32_pair(json, len, "q", &out->q_min, &out->q_max);
  if (!has_q_pair && has_y_pair) {
    out->q_min = out->y_min;
    out->q_max = out->y_max;
  } else if (has_q_pair && !has_y_pair) {
    out->y_min = out->q_min;
    out->y_max = out->q_max;
  }

  if (json_get_t(json, len, "grid", PUI_J_OBJ, &v)) {
    static const jfield_t k_grf[] = {
      { "c",  offsetof(pui_graph_t, grid_color), 0, JF_COL },
      { "nx", offsetof(pui_graph_t, grid_nx),    0, JF_U8  },
      { "ny", offsetof(pui_graph_t, grid_ny),    0, JF_U8  },
    };
    json_parse_fields(v.p, v.len, out, k_grf, 3);
    out->grid_dash = pui_json_get_dash(v.p, v.len, "d", out->grid_dash);
  }

  if (json_get_t(json, len, "bands", PUI_J_ARR, &v)) {
    size_t cur = 0;
    pui_jval_t it;
    while (out->band_count < PUI_GRAPH_MAX_BANDS &&
           pui_json_arr_next(v.p, v.len, &cur, &it)) {
      pui_graph_band_t *b = &out->bands[out->band_count];
      int32_t x0 = 0, x1 = 0, fl = PUI_GFILL_CHECKER_25;
      b->color = PUI_COLOR_DARK_GRAY;
      if (it.type == PUI_J_OBJ) {
        pui_json_get_int(it.p, it.len, "x0", &x0);
        pui_json_get_int(it.p, it.len, "x1", &x1);
        json_get_int2(it.p, it.len, "f", "fill", &fl);
        pui_json_get_color(it.p, it.len, "c", &b->color);
      } else if (it.type == PUI_J_ARR) {
        pui_jval_t e[4];
        uint8_t ne = json_arr_unpack(&it, e, 4);
        if (ne == 0) continue;
        pui_json_val_int(&e[0], &x0);
        if (ne >= 2) pui_json_val_int(&e[1], &x1);
        if (ne >= 3) pui_json_val_int(&e[2], &fl);
        if (ne >= 4) b->color = pui_parse_color(e[3].p, e[3].len);
        if (x1 <= 100 && x0 <= 100) { x0 *= 10; x1 *= 10; }
      } else {
        continue;
      }
      b->x0 = (uint16_t)clamp_i32(x0, 0, 1000);
      b->x1 = (uint16_t)clamp_i32(x1, 0, 1000);
      b->fill = (uint8_t)clamp_i32(fl, 0, 5);
      out->band_count++;
    }
  }

  if (json_get_t(json, len, "series", PUI_J_ARR, &v)) {
    size_t cur = 0;
    pui_jval_t it;
    while (out->series_count < PUI_GRAPH_MAX_SERIES &&
           pui_json_arr_next(v.p, v.len, &cur, &it)) {
      if (it.type != PUI_J_OBJ) continue;
      pui_graph_series_t *s = &out->series[out->series_count];
      memset(s, 0, sizeof(*s));
      parse_series_meta(it.p, it.len, &s->style, &s->dash, &s->fill, &s->color, &s->fill_color);
      static const jfield_t k_sf[] = {
        { "u",   offsetof(pui_graph_series_t, unit),  sizeof(s->unit), JF_STR },
        { "dec", offsetof(pui_graph_series_t, y_dec), 0,               JF_DEC },
        { "tag", offsetof(pui_graph_series_t, tag),   sizeof(s->tag),  JF_STR },
      };
      json_parse_fields(it.p, it.len, s, k_sf, 3);
      bool has_sq = parse_i32_pair(it.p, it.len, "q", &s->q_min, &s->q_max);
      bool has_sy = parse_i32_pair(it.p, it.len, "y", &s->d_min, &s->d_max);
      if (has_sq && !has_sy) { s->d_min = s->q_min; s->d_max = s->q_max; }
      else if (has_sy && !has_sq) { s->q_min = s->d_min; s->q_max = s->d_max; }
      parse_series_points(it.p, it.len, s);
      out->series_count++;
    }
  }

  if (json_get_t(json, len, "y_lines", PUI_J_ARR, &v)) {
    parse_ylines_arr(v.p, v.len, out);
  }
  return true;
}

/* ---- Element Type Helper ---- */
static uint8_t parse_elem_type(const char *s, size_t len) {
  static const struct { char name[8]; uint8_t ty; } k_et[] = {
    { "header",  PUI_EL_HEADER  }, { "hdr",    PUI_EL_HEADER  },
    { "text",    PUI_EL_TEXT    }, { "txt",    PUI_EL_TEXT    },
    { "bar",     PUI_EL_BAR     }, { "radial", PUI_EL_BAR     },
    { "card",    PUI_EL_CARD    }, { "graph",  PUI_EL_GRAPH   },
    { "kv",      PUI_EL_KV      }, { "divider",PUI_EL_DIVIDER },
    { "div",     PUI_EL_DIVIDER }, { "footer", PUI_EL_FOOTER  },
    { "ftr",     PUI_EL_FOOTER  }, { "alert",  PUI_EL_ALERT   },
    { "button",  PUI_EL_BUTTON  }, { "btn",    PUI_EL_BUTTON  },
    { "toggle",  PUI_EL_BUTTON  }, { "switch", PUI_EL_BUTTON  },
  };
  for (size_t i = 0; i < sizeof(k_et) / sizeof(k_et[0]); i++) {
    if (streq_ci(s, len, k_et[i].name)) return k_et[i].ty;
  }
  return PUI_EL_NONE;
}

/* ---- Screen Parser (Menu or Canvas) ---- */
bool pui_parse_screen(const char *json, size_t len, pui_screen_t *out) {
  if (!json || !out || len < 2) return false;
  memset(out, 0, sizeof(*out));

  pui_json_get_str(json, len, "path", out->path, sizeof(out->path));
  pui_json_get_uint(json, len, "hash", &out->hash);
  if (out->hash == 0) out->hash = pui_fnv1a(json, len);

  char kind[16];
  kind[0] = '\0';
  pui_json_get_str(json, len, "kind", kind, sizeof(kind));

  pui_jval_t rows_v, els_v;
  bool has_rows = json_get_t(json, len, "rows", PUI_J_ARR, &rows_v);
  bool has_els = json_get_arr2(json, len, "el", "els", &els_v) ||
                 json_get_t(json, len, "elements", PUI_J_ARR, &els_v);

  if (strcmp(kind, "menu") == 0 || (kind[0] == '\0' && has_rows)) {
    out->kind = PUI_KIND_MENU;
    pui_menu_t *m = &out->u.menu;
    json_get_str2(json, len, "title", "t", m->title, sizeof(m->title));
    if (has_rows) {
      size_t cur = 0;
      pui_jval_t it;
      while (m->row_count < PUI_MAX_MENU_ROWS &&
             pui_json_arr_next(rows_v.p, rows_v.len, &cur, &it)) {
        if (it.type != PUI_J_OBJ) continue;
        pui_menu_row_t *r = &m->rows[m->row_count];
        memset(r, 0, sizeof(*r));
        r->icon_color = PUI_COLOR_WHITE;
        r->badge_color = PUI_COLOR_CYAN;

        static const jfield_t k_rf[] = {
          { "id",     offsetof(pui_menu_row_t, id),          sizeof(r->id),    JF_ID   },
          { "title",  offsetof(pui_menu_row_t, title),       sizeof(r->title), JF_STR  },
          { "t",      offsetof(pui_menu_row_t, title),       sizeof(r->title), JF_STR  },
          { "sub",    offsetof(pui_menu_row_t, sub),         sizeof(r->sub),   JF_STR  },
          { "s",      offsetof(pui_menu_row_t, sub),         sizeof(r->sub),   JF_STR  },
          { "badge",  offsetof(pui_menu_row_t, badge),       sizeof(r->badge), JF_STR  },
          { "b",      offsetof(pui_menu_row_t, badge),       sizeof(r->badge), JF_STR  },
          { "c",      offsetof(pui_menu_row_t, icon_color),  0,                JF_COL  },
          { "bc",     offsetof(pui_menu_row_t, badge_color), 0,                JF_COL  },
          { "dis",    offsetof(pui_menu_row_t, flags),       PUI_ROW_FLAG_DISABLED, JF_FLAG },
          { "toggle", offsetof(pui_menu_row_t, flags),       PUI_ROW_FLAG_TOGGLE,   JF_FLAG },
        };
        json_parse_fields(it.p, it.len, r, k_rf, (uint8_t)(sizeof(k_rf) / sizeof(k_rf[0])));
        if (!json_get_str2(it.p, it.len, "to", "open", r->target, sizeof(r->target))) {
          if (json_get_id_str(it.p, it.len, "act", r->target, sizeof(r->target))) {
            r->flags |= PUI_ROW_FLAG_ACT;
          }
        }
        if (!json_get_str2(it.p, it.len, "lopen", "lo", r->ltarget, sizeof(r->ltarget))) {
          bool lact_b = false;
          if (json_get_id_str(it.p, it.len, "lact", r->ltarget, sizeof(r->ltarget)) ||
              json_get_id_str(it.p, it.len, "la", r->ltarget, sizeof(r->ltarget))) {
            r->flags |= PUI_ROW_FLAG_LACT;
          } else if ((pui_json_get_bool(it.p, it.len, "lact", &lact_b) && lact_b) ||
                     (pui_json_get_bool(it.p, it.len, "la", &lact_b) && lact_b)) {
            copy_str(r->ltarget, sizeof(r->ltarget), "long");
            r->flags |= PUI_ROW_FLAG_LACT;
          }
        }
        parse_icon_fields(it.p, it.len, &r->icon_id, &r->icon_hash);
        m->row_count++;
      }
    }
    return true;
  }

  if (strcmp(kind, "canvas") == 0 || (kind[0] == '\0' && has_els)) {
    out->kind = PUI_KIND_CANVAS;
    pui_canvas_t *c = &out->u.canvas;
    c->bg_color = PUI_COLOR_BLACK;
    c->focus_idx = 0xFFu;
    pui_json_get_color(json, len, "bg", &c->bg_color);
    static const jfield_t k_bf[] = {
      { "sel",  offsetof(pui_canvas_t, on_select),      sizeof(c->on_select),      JF_ID },
      { "up",   offsetof(pui_canvas_t, on_up),          sizeof(c->on_up),          JF_ID },
      { "dn",   offsetof(pui_canvas_t, on_down),        sizeof(c->on_down),        JF_ID },
      { "lsel", offsetof(pui_canvas_t, on_long_select), sizeof(c->on_long_select), JF_ID },
    };
    json_parse_fields(json, len, c, k_bf, 4);
    pui_jval_t btn_v;
    if (json_get_t(json, len, "btn", PUI_J_OBJ, &btn_v)) {
      json_parse_fields(btn_v.p, btn_v.len, c, k_bf, 4);
    }

    if (has_els) {
      size_t cur = 0;
      pui_jval_t it;
      uint8_t half_toggle = 0;
      while (c->elem_count < PUI_MAX_CANVAS_ELEMS &&
             pui_json_arr_next(els_v.p, els_v.len, &cur, &it)) {
        if (it.type != PUI_J_OBJ) continue;
        char ty[16];
        ty[0] = '\0';
        json_get_str2(it.p, it.len, "k", "type", ty, sizeof(ty));
        uint8_t et = parse_elem_type(ty, strlen(ty));
        if (et == PUI_EL_NONE) continue;

        pui_elem_t *el = &c->elems[c->elem_count];
        memset(el, 0, sizeof(*el));
        el->type = et;
        el->color = PUI_COLOR_WHITE;
        el->bg_color = PUI_COLOR_CLEAR;
        el->lo = 20;
        el->hi = 80;
        if (strcmp(ty, "radial") == 0) el->style = 1;

        static const jfield_t k_ef[] = {
          { "id",      offsetof(pui_elem_t, id),       sizeof(el->id), JF_ID   },
          { "label",   offsetof(pui_elem_t, t),        sizeof(el->t),  JF_STR  },
          { "title",   offsetof(pui_elem_t, t),        sizeof(el->t),  JF_STR  },
          { "t",       offsetof(pui_elem_t, t),        sizeof(el->t),  JF_STR  },
          { "b",       offsetof(pui_elem_t, v),        sizeof(el->v),  JF_STR  },
          { "v",       offsetof(pui_elem_t, v),        sizeof(el->v),  JF_STR  },
          { "sub",     offsetof(pui_elem_t, s),        sizeof(el->s),  JF_STR  },
          { "s",       offsetof(pui_elem_t, s),        sizeof(el->s),  JF_STR  },
          { "pct",     offsetof(pui_elem_t, num),      0,              JF_I32  },
          { "v",       offsetof(pui_elem_t, num),      0,              JF_I32  },
          { "st",      offsetof(pui_elem_t, style),    0,              JF_U8   },
          { "warn_lo", offsetof(pui_elem_t, lo),       0,              JF_U8   },
          { "lo",      offsetof(pui_elem_t, lo),       0,              JF_U8   },
          { "warn_hi", offsetof(pui_elem_t, hi),       0,              JF_U8   },
          { "hi",      offsetof(pui_elem_t, hi),       0,              JF_U8   },
          { "fg",      offsetof(pui_elem_t, color),    0,              JF_COL  },
          { "c",       offsetof(pui_elem_t, color),    0,              JF_COL  },
          { "bg",      offsetof(pui_elem_t, bg_color), 0,              JF_COL  },
          { "on",      offsetof(pui_elem_t, flags),    PUI_EL_FLAG_ON, JF_FLAG },
        };
        json_parse_fields(it.p, it.len, el, k_ef, (uint8_t)(sizeof(k_ef) / sizeof(k_ef[0])));
        if (!json_get_str2(it.p, it.len, "to", "open", el->to, sizeof(el->to))) {
          if (json_get_id_str(it.p, it.len, "act", el->to, sizeof(el->to))) {
            el->flags |= PUI_EL_FLAG_ACT;
          }
        }
        if (el->v[0] == 'O' && el->v[1] == 'N' && el->v[2] == '\0') {
          el->flags |= PUI_EL_FLAG_ON;
        }

        int32_t tmp = 0;
        bool rad = false;
        if (pui_json_get_bool(it.p, it.len, "radial", &rad) && rad) el->style = 1;

        if (pui_json_get_int(it.p, it.len, "f", &tmp)) {
          el->font = (uint8_t)tmp;
        } else {
          char fs[8];
          if (pui_json_get_str(it.p, it.len, "font", fs, sizeof(fs))) {
            static const struct { char k[4]; uint8_t f; } k_fm[] = {
              { "sm", 0 }, { "md", 3 }, { "lg", 4 }, { "xl", 5 }, { "num", 6 },
            };
            for (size_t fi = 0; fi < 5; fi++) {
              if (strcmp(fs, k_fm[fi].k) == 0) { el->font = k_fm[fi].f; break; }
            }
          }
        }
        if (pui_json_get_int(it.p, it.len, "a", &tmp)) {
          el->align = (uint8_t)tmp;
        } else {
          char al[8];
          if (pui_json_get_str(it.p, it.len, "align", al, sizeof(al))) {
            el->align = (al[0] == 'c') ? 1 : (al[0] == 'r' ? 2 : 0);
          }
        }
        if (pui_json_get_int(it.p, it.len, "col", &tmp)) {
          el->col = (uint8_t)tmp;
          half_toggle = 0;
        } else {
          char sp[12];
          if (pui_json_get_str(it.p, it.len, "span", sp, sizeof(sp)) && strcmp(sp, "half") == 0) {
            half_toggle = (half_toggle == 1) ? 2 : 1;
            el->col = half_toggle;
          } else {
            half_toggle = 0;
          }
        }
        parse_icon_fields(it.p, it.len, &el->icon_id, &el->icon_hash);

        bool show = true;
        if (pui_json_get_bool(it.p, it.len, "show", &show)) {
          if (!show) el->flags |= PUI_EL_FLAG_HIDDEN;
        } else if (et == PUI_EL_ALERT && !el->t[0]) {
          el->flags |= PUI_EL_FLAG_HIDDEN;
        }

        if (et == PUI_EL_GRAPH && !c->has_graph) {
          c->has_graph = pui_parse_graph(it.p, it.len, &c->graph);
        }
        if (et == PUI_EL_BUTTON && c->focus_idx == 0xFFu && !(el->flags & PUI_EL_FLAG_HIDDEN)) {
          c->focus_idx = c->elem_count;
        }
        c->elem_count++;
      }
    }
    return true;
  }

  return false;
}

/* Forward declaration for widget initial values */
static uint8_t apply_tuple_arrays(const char *obj, size_t len, pui_screen_t *scr,
                                  pui_home_t *home, int8_t widget_idx);

static bool parse_mini_graph(const char *json, size_t len, pui_mini_graph_t *out) {
  if (!json || !out || len < 2) return false;
  memset(out, 0, sizeof(*out));
  out->bg_color = PUI_COLOR_BLACK;
  out->border_color = PUI_COLOR_DARK_GRAY;
  out->grid_color = PUI_COLOR_DARK_GRAY;

  pui_json_get_color(json, len, "bg", &out->bg_color);
  pui_json_get_color(json, len, "bc", &out->border_color);
  pui_jval_t v;
  if (json_get_t(json, len, "grid", PUI_J_OBJ, &v)) {
    pui_json_get_color(v.p, v.len, "c", &out->grid_color);
  }

  if (json_get_t(json, len, "series", PUI_J_ARR, &v)) {
    size_t cur = 0;
    pui_jval_t it;
    while (out->series_count < PUI_MINI_SERIES &&
           pui_json_arr_next(v.p, v.len, &cur, &it)) {
      if (it.type != PUI_J_OBJ) continue;
      pui_mini_series_t *s = &out->series[out->series_count];
      memset(s, 0, sizeof(*s));
      parse_series_meta(it.p, it.len, &s->style, &s->dash, &s->fill, &s->color, &s->fill_color);
      pui_jval_t pv;
      if (json_get_t(it.p, it.len, "p64", PUI_J_STR, &pv) && pv.len >= 2) {
        int n = pui_base64_decode(pv.p + 1, pv.len - 2, s_tmp_gpts, PUI_GRAPH_MAX_PTS);
        if (n > 0) push_pts_u8(s->pts, &s->count, PUI_MINI_PTS, s_tmp_gpts, n, true);
      }
      out->series_count++;
    }
  }
  return true;
}

/* ---- Home Deck & Catalog Parsers ---- */
static void parse_widget_obj(const char *obj, size_t len, pui_widget_t *w,
                             pui_home_t *home_opt, int8_t idx_opt) {
  memset(w, 0, sizeof(*w));
  w->color = PUI_COLOR_CYAN;
  w->sub2_color = PUI_COLOR_YELLOW;
  w->bar_pct = -1;
  w->style = PUI_WSTYLE_DEFAULT;
  w->mini_slot = -1;
  char mod[16] = {0}, wid[16] = {0};
  if (pui_json_get_str(obj, len, "mod", mod, sizeof(mod)) &&
      pui_json_get_str(obj, len, "wid", wid, sizeof(wid))) {
    format_widget_id(w->id, sizeof(w->id), mod, wid);
  } else {
    pui_json_get_str(obj, len, "id", w->id, sizeof(w->id));
  }
  static const jfield_t k_wf[] = {
    { "path",   offsetof(pui_widget_t, path),  sizeof(w->path),  JF_STR },
    { "target", offsetof(pui_widget_t, path),  sizeof(w->path),  JF_STR },
    { "to",     offsetof(pui_widget_t, path),  sizeof(w->path),  JF_STR },
    { "title",  offsetof(pui_widget_t, title), sizeof(w->title), JF_STR },
    { "t",      offsetof(pui_widget_t, title), sizeof(w->title), JF_STR },
    { "val",    offsetof(pui_widget_t, val),   sizeof(w->val),   JF_STR },
    { "v",      offsetof(pui_widget_t, val),   sizeof(w->val),   JF_STR },
    { "sub",    offsetof(pui_widget_t, sub),   sizeof(w->sub),   JF_STR },
    { "s",      offsetof(pui_widget_t, sub),   sizeof(w->sub),   JF_STR },
    { "c",      offsetof(pui_widget_t, color), 0,                JF_COL },
  };
  json_parse_fields(obj, len, w, k_wf, (uint8_t)(sizeof(k_wf) / sizeof(k_wf[0])));
  parse_icon_fields(obj, len, &w->icon_id, &w->icon_hash);
  int32_t tmp = 0;
  if (json_get_int2(obj, len, "p", "pct", &tmp)) {
    w->bar_pct = (int8_t)clamp_i32(tmp, 0, 100);
  }

  /* Inspect canonical nested schema `s` (bar, hero_bar, hero_val, or mini-graph) */
  pui_jval_t sv;
  if (json_get_t(obj, len, "s", PUI_J_OBJ, &sv)) {
    pui_jval_t elv;
    if (json_get_t(sv.p, sv.len, "el", PUI_J_ARR, &elv)) {
      size_t cur = 0;
      pui_jval_t eit;
      while (pui_json_arr_next(elv.p, elv.len, &cur, &eit)) {
        if (eit.type != PUI_J_OBJ) continue;
        char ty[12] = {0};
        pui_json_get_str(eit.p, eit.len, "type", ty, sizeof(ty));
        bool hero_b = false;
        int32_t st_v = 0;
        bool is_hero = (pui_json_get_bool(eit.p, eit.len, "hero", &hero_b) && hero_b) ||
                       (pui_json_get_int(eit.p, eit.len, "style", &st_v) && st_v == 1);
        if (strcmp(ty, "bar") == 0) {
          if (w->bar_pct < 0) w->bar_pct = 0;
          json_get_color2(eit.p, eit.len, "fg", "c", &w->color);
          bool rad_b = false;
          if (is_hero || (pui_json_get_bool(eit.p, eit.len, "radial", &rad_b) && rad_b)) {
            w->style = PUI_WSTYLE_HERO_BAR;
          }
        } else if (strcmp(ty, "text") == 0) {
          if (is_hero && w->style == PUI_WSTYLE_DEFAULT) {
            w->style = PUI_WSTYLE_HERO_VAL;
            json_get_color2(eit.p, eit.len, "fg", "c", &w->color);
          }
        } else if (strcmp(ty, "graph") == 0 && home_opt && idx_opt >= 0 &&
                   w->mini_slot < 0 && home_opt->mini_graph_count < PUI_HOME_MINI_MAX) {
          uint8_t slot = home_opt->mini_graph_count;
          if (parse_mini_graph(eit.p, eit.len, &home_opt->mini_graphs[slot])) {
            w->mini_slot = (int8_t)slot;
            w->style = PUI_WSTYLE_GRAPH;
            home_opt->mini_graph_count++;
          }
        }
      }
    }
  }

  /* Apply canonical nested initial values `v` object if present */
  pui_jval_t vv;
  if (home_opt && idx_opt >= 0 && json_get_t(obj, len, "v", PUI_J_OBJ, &vv)) {
    apply_tuple_arrays(vv.p, vv.len, NULL, home_opt, idx_opt);
  }
}

bool pui_parse_home(const char *json, size_t len, pui_home_t *out) {
  if (!json || !out || len < 2) return false;
  memset(out, 0, sizeof(*out));
  for (uint8_t i = 0; i < PUI_MAX_HOME_WIDGETS; i++) {
    out->widgets[i].bar_pct = -1;
    out->widgets[i].mini_slot = -1;
  }
  if (!pui_json_get_str(json, len, "title", out->title, sizeof(out->title))) {
    copy_str(out->title, sizeof(out->title), "BTGW Home");
  }
  pui_json_get_uint(json, len, "hash", &out->hash);
  if (out->hash == 0) out->hash = pui_fnv1a(json, len);

  pui_jval_t arr;
  if (!json_get_arr2(json, len, "widgets", "items", &arr)) return false;
  size_t cur = 0;
  pui_jval_t it;
  while (out->count < PUI_MAX_HOME_WIDGETS &&
         pui_json_arr_next(arr.p, arr.len, &cur, &it)) {
    if (it.type != PUI_J_OBJ) continue;
    int8_t idx = (int8_t)out->count++;
    parse_widget_obj(it.p, it.len, &out->widgets[idx], out, idx);
  }
  return true;
}

bool pui_parse_widget_catalog(const char *json, size_t len, pui_widget_catalog_t *out) {
  if (!json || !out || len < 2) return false;
  memset(out, 0, sizeof(*out));
  pui_jval_t arr;
  if (!json_get_arr2(json, len, "widgets", "items", &arr)) return false;
  size_t cur = 0;
  pui_jval_t it;
  while (out->count < PUI_MAX_CATALOG_WIDGETS &&
         pui_json_arr_next(arr.p, arr.len, &cur, &it)) {
    if (it.type != PUI_J_OBJ) continue;
    parse_widget_obj(it.p, it.len, &out->items[out->count++], NULL, -1);
  }
  return true;
}

/* ---- Modal & Toast Parsers ---- */
bool pui_parse_modal(const char *json, size_t len, pui_modal_t *out) {
  if (!json || !out || len < 2) return false;
  memset(out, 0, sizeof(*out));

  char kind[16];
  kind[0] = '\0';
  pui_json_get_str(json, len, "kind", kind, sizeof(kind));
  if (strcmp(kind, "adjust") == 0) out->kind = PUI_MODAL_ADJUST;
  else if (strcmp(kind, "confirm") == 0) out->kind = PUI_MODAL_CONFIRM;
  else if (strcmp(kind, "graph_adjust") == 0) out->kind = PUI_MODAL_GRAPH_ADJUST;
  else return false;

  if (!json_get_id_str(json, len, "id", out->id, sizeof(out->id))) {
    json_get_id_str(json, len, "act", out->id, sizeof(out->id));
  }
  out->min_val = 0;
  out->max_val = 100;
  out->step = 1;
  out->cur_val = 0;
  out->ch = -1;
  out->bound = 1;
  static const jfield_t k_mf[] = {
    { "path",   offsetof(pui_modal_t, path),      sizeof(out->path),  JF_STR  },
    { "title",  offsetof(pui_modal_t, title),     sizeof(out->title), JF_STR  },
    { "t",      offsetof(pui_modal_t, title),     sizeof(out->title), JF_STR  },
    { "s",      offsetof(pui_modal_t, body),      sizeof(out->body),  JF_STR  },
    { "body",   offsetof(pui_modal_t, body),      sizeof(out->body),  JF_STR  },
    { "hint",   offsetof(pui_modal_t, hint),      sizeof(out->hint),  JF_STR  },
    { "unit",   offsetof(pui_modal_t, unit),      sizeof(out->unit),  JF_STR  },
    { "min",    offsetof(pui_modal_t, min_val),   0,                  JF_I32  },
    { "max",    offsetof(pui_modal_t, max_val),   0,                  JF_I32  },
    { "step",   offsetof(pui_modal_t, step),      0,                  JF_I32  },
    { "val",    offsetof(pui_modal_t, cur_val),   0,                  JF_I32  },
    { "v",      offsetof(pui_modal_t, cur_val),   0,                  JF_I32  },
    { "danger", offsetof(pui_modal_t, danger),    0,                  JF_BOOL },
    { "gpath",  offsetof(pui_modal_t, gpath),     sizeof(out->gpath), JF_STR  },
    { "sep",    offsetof(pui_modal_t, sep_y),     0,                  JF_BOOL },
    { "dec",    offsetof(pui_modal_t, dec),       0,                  JF_DEC  },
    { "other",  offsetof(pui_modal_t, other_val), 0,                  JF_I32  },
  };
  json_parse_fields(json, len, out, k_mf, (uint8_t)(sizeof(k_mf) / sizeof(k_mf[0])));
  if (out->step <= 0) out->step = 1;
  uint8_t bgc = 0;
  if (pui_json_get_color(json, len, "bg", &bgc) && (bgc == 224 || bgc == 240)) {
    out->danger = true;
  }

  pui_jval_t pv;
  if (json_get_t(json, len, "presets", PUI_J_ARR, &pv)) {
    size_t cur = 0;
    pui_jval_t it;
    while (out->preset_count < 12 && pui_json_arr_next(pv.p, pv.len, &cur, &it)) {
      int32_t x = 0;
      if (pui_json_val_int(&it, &x)) out->presets[out->preset_count++] = x;
    }
  }

  char mode_s[16] = {0}, fmt_s[16] = {0};
  if (pui_json_get_str(json, len, "mode", mode_s, sizeof(mode_s))) {
    if (strcmp(mode_s, "timer") == 0) {
      out->mode = PUI_ADJ_TIMER;
      if (out->max_val == 100 && !pui_json_get_int(json, len, "max", &out->max_val)) {
        out->max_val = 86400;
      }
      out->fmt = PUI_FMT_DUR_S;
    } else if (strcmp(mode_s, "presets") == 0) {
      out->mode = PUI_ADJ_PRESETS;
    } else {
      out->mode = PUI_ADJ_LINEAR;
    }
  } else if (out->preset_count > 0) {
    out->mode = PUI_ADJ_PRESETS;
  }
  if (pui_json_get_str(json, len, "fmt", fmt_s, sizeof(fmt_s))) {
    if (strcmp(fmt_s, "dur_s") == 0 || strcmp(fmt_s, "off_s") == 0) out->fmt = PUI_FMT_DUR_S;
    else if (strcmp(fmt_s, "dur_min") == 0) out->fmt = PUI_FMT_DUR_MIN;
    else out->fmt = PUI_FMT_NUM;
  }

  if (out->kind == PUI_MODAL_GRAPH_ADJUST) {
    int32_t ch = -1;
    if (pui_json_get_int(json, len, "ch", &ch) && ch >= -1 && ch < PUI_GRAPH_MAX_SERIES) {
      out->ch = (int8_t)ch;
    }
    char bstr[12] = {0};
    int32_t bint = 1;
    if (pui_json_get_str(json, len, "bound", bstr, sizeof(bstr))) {
      static const char k_bn[4][6] = { "min", "max", "color", "style" };
      for (uint8_t i = 0; i < 4; i++) {
        if (strcmp(bstr, k_bn[i]) == 0) { out->bound = i; break; }
      }
    } else if (pui_json_get_int(json, len, "bound", &bint) && bint >= 0 && bint <= 3) {
      out->bound = (uint8_t)bint;
    }
  }
  return true;
}

bool pui_parse_toast(const char *json, size_t len, pui_toast_t *out) {
  if (!json || !out || len < 2) return false;
  memset(out, 0, sizeof(*out));
  out->color = PUI_COLOR_COBALT;
  out->duration_ms = 2000;
  if (!json_get_str2(json, len, "t", "text", out->text, sizeof(out->text))) {
    return false;
  }
  pui_json_get_color(json, len, "c", &out->color);
  int32_t ms = 2000;
  if (pui_json_get_int(json, len, "ms", &ms)) {
    if (ms < 400) ms = 400;
    if (ms > 10000) ms = 10000;
    out->duration_ms = (uint16_t)ms;
  }
  return true;
}

/* ---- Live Patch Application (t/b/r/g/y/a/w) ---- */
#if defined(PUI_HOST_TEST) || defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
static uint8_t apply_single_patch(const char *obj, size_t len, pui_screen_t *scr, pui_home_t *home) {
  uint8_t changed = 0;
  char id[24];
  id[0] = '\0';
  json_get_id_str(obj, len, "id", id, sizeof(id));

  /* Optional path check: if patch specifies path and screen doesn't match, skip screen ops */
  char ppath[36];
  bool scr_ok = (scr != NULL && scr->kind != PUI_KIND_NONE);
  if (scr_ok && pui_json_get_str(obj, len, "path", ppath, sizeof(ppath))) {
    if (strcmp(ppath, scr->path) != 0) scr_ok = false;
  }

  /* Patch canvas element by id: t (text/title), b/v (badge/value/bar pct), s (sub), a (alert) */
  if (scr_ok && scr->kind == PUI_KIND_CANVAS) {
    pui_canvas_t *c = &scr->u.canvas;
    for (uint8_t i = 0; i < c->elem_count; i++) {
      pui_elem_t *el = &c->elems[i];
      if (id[0] && strcmp(el->id, id) != 0) continue;
      if (!id[0] && el->type != PUI_EL_ALERT) continue;

      char buf[36];
      if (pui_json_get_str(obj, len, "t", buf, sizeof(buf))) {
        strncpy(el->t, buf, sizeof(el->t) - 1);
        el->t[sizeof(el->t) - 1] = '\0';
        changed |= PUI_PATCH_SCREEN;
      }
      if (pui_json_get_str(obj, len, "b", buf, sizeof(buf)) ||
          pui_json_get_str(obj, len, "v", buf, sizeof(buf))) {
        strncpy(el->v, buf, sizeof(el->v) - 1);
        el->v[sizeof(el->v) - 1] = '\0';
        changed |= PUI_PATCH_SCREEN;
      }
      int32_t num = 0;
      if (pui_json_get_int(obj, len, "b", &num) ||
          pui_json_get_int(obj, len, "v", &num) ||
          pui_json_get_int(obj, len, "pct", &num)) {
        el->num = num;
        changed |= PUI_PATCH_SCREEN;
      }
      if (pui_json_get_str(obj, len, "s", buf, sizeof(buf))) {
        strncpy(el->s, buf, sizeof(el->s) - 1);
        el->s[sizeof(el->s) - 1] = '\0';
        changed |= PUI_PATCH_SCREEN;
      }
      uint8_t col = 0;
      if (pui_json_get_color(obj, len, "c", &col)) {
        el->color = col;
        changed |= PUI_PATCH_SCREEN;
      }
      if (el->type == PUI_EL_ALERT) {
        pui_jval_t av;
        if (pui_json_get(obj, len, "a", &av)) {
          if (av.type == PUI_J_OBJ) {
            bool show = true;
            if (pui_json_get_bool(av.p, av.len, "show", &show)) {
              if (show) el->flags &= (uint8_t)~PUI_EL_FLAG_HIDDEN;
              else el->flags |= PUI_EL_FLAG_HIDDEN;
            }
            pui_json_get_str(av.p, av.len, "t", el->t, sizeof(el->t));
            pui_json_get_color(av.p, av.len, "c", &el->bg_color);
            changed |= PUI_PATCH_SCREEN;
          } else if (av.type == PUI_J_STR) {
            pui_json_val_str(&av, el->t, sizeof(el->t));
            if (el->t[0]) el->flags &= (uint8_t)~PUI_EL_FLAG_HIDDEN;
            else el->flags |= PUI_EL_FLAG_HIDDEN;
            changed |= PUI_PATCH_SCREEN;
          } else if (av.type == PUI_J_BOOL) {
            if (av.p[0] == 't') el->flags &= (uint8_t)~PUI_EL_FLAG_HIDDEN;
            else el->flags |= PUI_EL_FLAG_HIDDEN;
            changed |= PUI_PATCH_SCREEN;
          }
        }
      }
    }

    /* Patch graph series (`g`) */
    pui_jval_t gv;
    if (c->has_graph && pui_json_get(obj, len, "g", &gv) && gv.type == PUI_J_OBJ) {
      int32_t si = 0;
      pui_json_get_int(gv.p, gv.len, "si", &si);
      if (si >= 0 && si < PUI_GRAPH_MAX_SERIES) {
        if ((uint8_t)si >= c->graph.series_count) {
          c->graph.series_count = (uint8_t)(si + 1);
        }
        pui_graph_series_t *s = &c->graph.series[si];
        int32_t ap = 0;
        if (pui_json_get_int(gv.p, gv.len, "append", &ap)) {
          if (ap < 0) ap = 0;
          if (ap > 255) ap = 255;
          if (s->count < PUI_GRAPH_MAX_PTS) {
            s->pts[s->count++] = (uint8_t)ap;
          } else {
            memmove(s->pts, s->pts + 1, PUI_GRAPH_MAX_PTS - 1);
            s->pts[PUI_GRAPH_MAX_PTS - 1] = (uint8_t)ap;
          }
          changed |= PUI_PATCH_SCREEN | PUI_PATCH_GRAPH;
        } else {
          parse_series_points(gv.p, gv.len, s);
          changed |= PUI_PATCH_SCREEN | PUI_PATCH_GRAPH;
        }
      }
    }

    /* Patch graph y_lines (`y` legacy object array; canonical tuple arrays are handled by apply_tuple_arrays) */
    pui_jval_t yv;
    if (c->has_graph && pui_json_get(obj, len, "y", &yv) && yv.type == PUI_J_ARR) {
      size_t ycur = 0;
      pui_jval_t yfirst;
      if (pui_json_arr_next(yv.p, yv.len, &ycur, &yfirst) && yfirst.type == PUI_J_OBJ) {
        parse_ylines_arr(yv.p, yv.len, &c->graph);
        changed |= PUI_PATCH_SCREEN | PUI_PATCH_GRAPH;
      }
    }
  }

  /* Patch menu row (`r` object or by `id`) */
  if (scr_ok && scr->kind == PUI_KIND_MENU) {
    pui_menu_t *m = &scr->u.menu;
    pui_jval_t rv;
    const char *ro = obj;
    size_t rl = len;
    if (pui_json_get(obj, len, "r", &rv) && rv.type == PUI_J_OBJ) {
      ro = rv.p;
      rl = rv.len;
    }
    int32_t ridx = -1;
    pui_json_get_int(ro, rl, "idx", &ridx);
    char rid[20];
    rid[0] = '\0';
    if (!json_get_id_str(ro, rl, "id", rid, sizeof(rid)) && id[0]) {
      strncpy(rid, id, sizeof(rid) - 1);
      rid[sizeof(rid) - 1] = '\0';
    }
    for (uint8_t i = 0; i < m->row_count; i++) {
      if ((ridx >= 0 && i == (uint8_t)ridx) ||
          (ridx < 0 && rid[0] && strcmp(m->rows[i].id, rid) == 0)) {
        pui_menu_row_t *row = &m->rows[i];
        if (pui_json_get_str(ro, rl, "t", row->title, sizeof(row->title))) changed |= PUI_PATCH_SCREEN;
        if (pui_json_get_str(ro, rl, "s", row->sub, sizeof(row->sub)))     changed |= PUI_PATCH_SCREEN;
        if (pui_json_get_str(ro, rl, "b", row->badge, sizeof(row->badge))) changed |= PUI_PATCH_SCREEN;
        if (pui_json_get_color(ro, rl, "c", &row->icon_color))             changed |= PUI_PATCH_SCREEN;
        if (pui_json_get_color(ro, rl, "bc", &row->badge_color))           changed |= PUI_PATCH_SCREEN;
      }
    }
  }

  /* Patch Home Deck widget (`w` object or matching `id`) */
  if (home && home->count > 0) {
    pui_jval_t wv;
    const char *wo = obj;
    size_t wl = len;
    if (pui_json_get(obj, len, "w", &wv) && wv.type == PUI_J_OBJ) {
      wo = wv.p;
      wl = wv.len;
    }
    char wid[20];
    wid[0] = '\0';
    if (!pui_json_get_str(wo, wl, "id", wid, sizeof(wid)) && id[0]) {
      strncpy(wid, id, sizeof(wid) - 1);
      wid[sizeof(wid) - 1] = '\0';
    }
    if (wid[0]) {
      for (uint8_t i = 0; i < home->count; i++) {
        if (strcmp(home->widgets[i].id, wid) == 0) {
          pui_widget_t *w = &home->widgets[i];
          if (pui_json_get_str(wo, wl, "t", w->title, sizeof(w->title))) changed |= PUI_PATCH_HOME;
          if (pui_json_get_str(wo, wl, "v", w->val, sizeof(w->val)))     changed |= PUI_PATCH_HOME;
          if (pui_json_get_str(wo, wl, "s", w->sub, sizeof(w->sub)))     changed |= PUI_PATCH_HOME;
          if (pui_json_get_color(wo, wl, "c", &w->color))                changed |= PUI_PATCH_HOME;
          int32_t pct = 0;
          if (pui_json_get_int(wo, wl, "p", &pct) || pui_json_get_int(wo, wl, "pct", &pct)) {
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            w->bar_pct = (int8_t)pct;
            changed |= PUI_PATCH_HOME;
          }
        }
      }
    }
  }

  return changed;
}
#endif /* PUI_HOST_TEST || EMERY || GABBRO */

/* ---- Direct Graph Patch Application (shared by active screen & background snapshot) ---- */
PUI_NOINLINE bool pui_apply_graph_patch(const char *obj, size_t len, pui_graph_t *target_g) {
  if (!obj || !target_g || len < 2) return false;
  bool changed = false;

  uint16_t old_str = target_g->stride ? target_g->stride : 1u;
  uint32_t prev_abs_age = target_g->buf_end_age + (uint32_t)target_g->pan_offset * old_str;
  uint32_t prev_abs_span = (uint32_t)target_g->view_count * old_str;
  bool has_new_window = false;
  bool has_gtot = false;
  bool has_gy = false;
  bool has_gq = false;
  uint8_t gsy_has_d_mask = 0;
  uint8_t gsy_has_q_mask = 0;

  int32_t gm = 0;
  uint32_t gu = 0;
  if (pui_json_get_int(obj, len, "gm", &gm)) {
    uint8_t new_mask = (uint8_t)(gm & 0x1F);
    for (uint8_t i = 0; i < PUI_GRAPH_MAX_SERIES; i++) {
      if (!(new_mask & (1u << i))) {
        target_g->series[i].count = 0;
      }
    }
    target_g->series_mask = new_mask;
    changed = true;
  }
  if (pui_json_get_uint(obj, len, "gtot", &gu)) {
    target_g->total_hist = gu;
    has_gtot = true;
    changed = true;
  }
  if (pui_json_get_uint(obj, len, "gage", &gu)) {
    target_g->buf_end_age = gu;
    has_new_window = true;
    changed = true;
  }
  if (pui_json_get_uint(obj, len, "gstr", &gu) && gu >= 1u && gu <= 3600u) {
    target_g->stride = (uint16_t)gu;
    has_new_window = true;
    changed = true;
  }
  if (pui_json_get_int(obj, len, "gview", &gm) && gm >= 8 && gm <= PUI_GRAPH_MAX_PTS) {
    target_g->view_count = (uint8_t)gm;
    changed = true;
  }
  if (pui_json_get_int(obj, len, "gpan", &gm) && gm >= 0) {
    target_g->pan_offset = (uint16_t)gm;
    has_new_window = false; /* explicit pan overrides stitch */
    changed = true;
  }
  static const jfield_t k_gp[] = {
    { "ymin", offsetof(pui_graph_t, y_min_lbl), sizeof(target_g->y_min_lbl), JF_STR  },
    { "ymax", offsetof(pui_graph_t, y_max_lbl), sizeof(target_g->y_max_lbl), JF_STR  },
    { "gsep", offsetof(pui_graph_t, sep_y),     0,                           JF_BOOL },
  };
  if (json_parse_fields(obj, len, target_g, k_gp, 3)) changed = true;
  if (parse_i32_pair(obj, len, "gy", &target_g->y_min, &target_g->y_max)) {
    has_gy = true;
    if (target_g->q_max <= target_g->q_min) {
      target_g->q_min = target_g->y_min;
      target_g->q_max = target_g->y_max;
    }
    changed = true;
  }
  if (parse_i32_pair(obj, len, "gq", &target_g->q_min, &target_g->q_max)) {
    has_gq = true;
    changed = true;
  }

  /* Per-series Y-axis scale/domain updates: "gsy": [[si, d_min, d_max, q_min?, q_max?], ...] */
  pui_jval_t arr_v;
  if (json_get_t(obj, len, "gsy", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[5];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 5)) != 0) {
      int32_t si = 0, d0 = 0, d1 = 0;
      if (nv < 3 || !jval_i32_in(&v[0], 0, PUI_GRAPH_MAX_SERIES - 1, &si) ||
          !pui_json_val_int(&v[1], &d0) || !pui_json_val_int(&v[2], &d1)) continue;
      pui_graph_series_t *s = &target_g->series[si];
      s->d_min = d0;
      s->d_max = d1;
      gsy_has_d_mask |= (uint8_t)(1u << si);
      int32_t q0 = 0, q1 = 0;
      if (nv >= 5 && pui_json_val_int(&v[3], &q0) && pui_json_val_int(&v[4], &q1)) {
        s->q_min = q0;
        s->q_max = q1;
        gsy_has_q_mask |= (uint8_t)(1u << si);
      } else if (s->q_max <= s->q_min) {
        s->q_min = d0;
        s->q_max = d1;
      }
      changed = true;
    }
  }

  /* Per-series line style & color updates: "gss": [[si, style, color, dash?, fill?, fill_col?], ...] */
  if (json_get_t(obj, len, "gss", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[6];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 6)) != 0) {
      int32_t si = 0, st = 0;
      if (nv < 3 || !jval_i32_in(&v[0], 0, PUI_GRAPH_MAX_SERIES - 1, &si)) continue;
      pui_graph_series_t *s = &target_g->series[si];
      uint8_t old_col = s->color;
      if (jval_i32_in(&v[1], 1, 8, &st)) s->style = (uint8_t)st;
      uint8_t nc = 0;
      if (val_color(&v[2], &nc) && nc != PUI_COLOR_CLEAR) s->color = nc;
      if (nv >= 4) s->dash = parse_dash_val(&v[3], s->dash);
      if (s->style == PUI_GST_DASHED && s->dash == 0) s->dash = pui_dash_pack(4, 2);
      int32_t fl = 0;
      if (nv >= 5 && pui_json_val_int(&v[4], &fl)) s->fill = (uint8_t)clamp_i32(fl, 0, 5);
      if (nv >= 6 && val_color(&v[5], &nc) && nc != PUI_COLOR_CLEAR) s->fill_color = nc;
      else if (nv < 6 && s->color != old_col) s->fill_color = pui_dim_argb(s->color);
      changed = true;
    }
  }

  /* Graph point arrays: "g": [[el_id, series_idx, b64_pts, replace_flag?], ...] */
  if (json_get_t(obj, len, "g", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[4];
    uint8_t nv;
    uint8_t appended_max = 0;
    uint8_t stride_live_max = 0;
    uint8_t skipped_live_max = 0;
    bool any_replaced = false;
    while ((nv = json_tup_next(&arr_v, &cur, v, 4)) != 0) {
      int32_t si = 0, repl = 0;
      int n = decode_g_tup(v, nv, PUI_GRAPH_MAX_SERIES - 1, &si, &repl);
      if (n < 0) continue;
      if ((uint8_t)si >= target_g->series_count) target_g->series_count = (uint8_t)(si + 1);
      pui_graph_series_t *s = &target_g->series[si];

      if (repl != 0) {
        if ((gsy_has_d_mask & (1u << si)) && !(gsy_has_q_mask & (1u << si))) {
          s->q_min = s->d_min;
          s->q_max = s->d_max;
        }
        if (has_gy && !has_gq) {
          target_g->q_min = target_g->y_min;
          target_g->q_max = target_g->y_max;
        }
      }

      if (n == 0) {
        if (repl != 0) { s->count = 0; any_replaced = true; changed = true; }
        continue;
      }
      if (repl != 0 || s->count == 0) {
        push_pts_u8(s->pts, &s->count, PUI_GRAPH_MAX_PTS, s_tmp_gpts, n, true);
        if (repl != 0) any_replaced = true;
      } else if (target_g->nav_enabled && (target_g->buf_end_age > 0u || target_g->pan_offset > 0u)) {
        if ((uint8_t)n > skipped_live_max) skipped_live_max = (uint8_t)n;
      } else if (target_g->nav_enabled && target_g->stride > 1u) {
        if ((uint32_t)target_g->live_accum + (uint32_t)n >= (uint32_t)target_g->stride) {
          push_pts_u8(s->pts, &s->count, PUI_GRAPH_MAX_PTS, &s_tmp_gpts[n - 1], 1, false);
        } else {
          s->pts[s->count - 1] = s_tmp_gpts[n - 1];
        }
        if ((uint8_t)n > stride_live_max) stride_live_max = (uint8_t)n;
      } else {
        push_pts_u8(s->pts, &s->count, PUI_GRAPH_MAX_PTS, s_tmp_gpts, n, false);
        if ((uint8_t)n > appended_max) appended_max = (uint8_t)n;
      }
      changed = true;
    }
    if (any_replaced || has_new_window) target_g->live_accum = 0u;
    if (stride_live_max > 0u) {
      uint32_t acc = (uint32_t)target_g->live_accum + (uint32_t)stride_live_max;
      target_g->live_accum = (acc >= (uint32_t)target_g->stride) ? 0u : (uint16_t)acc;
    }
    if (skipped_live_max > 0u) target_g->buf_end_age += (uint32_t)skipped_live_max;
    uint32_t add_hist = stride_live_max ? stride_live_max
                      : (appended_max ? appended_max : skipped_live_max);
    if (add_hist > 0u && !has_gtot && target_g->total_hist > 0u) {
      target_g->total_hist += add_hist;
    }
    /* Zero-jump stitch when a lookahead/stride window replaces the buffer */
    if (any_replaced && has_new_window && target_g->nav_enabled) {
      uint16_t new_str = target_g->stride ? target_g->stride : 1u;
      uint8_t mask = target_g->series_mask ? target_g->series_mask : 0x1Fu;
      uint8_t max_c = 0, any_c = 0;
      for (uint8_t i = 0; i < target_g->series_count && i < PUI_GRAPH_MAX_SERIES; i++) {
        uint8_t sc = target_g->series[i].count;
        if (sc > any_c) any_c = sc;
        if ((mask & (1u << i)) && sc > max_c) max_c = sc;
      }
      if (max_c == 0) max_c = any_c;
      if (max_c == 0u) {
        target_g->pan_offset = 0u;
      } else {
        if (prev_abs_span > 0u) {
          uint32_t nv32 = (prev_abs_span + (uint32_t)new_str / 2u) / (uint32_t)new_str;
          if (nv32 < 8u) nv32 = 8u;
          if (nv32 > max_c && max_c >= 8u) nv32 = max_c;
          if (nv32 > PUI_GRAPH_MAX_PTS) nv32 = PUI_GRAPH_MAX_PTS;
          target_g->view_count = (uint8_t)nv32;
        }
        uint8_t vis = (target_g->view_count > 0 && target_g->view_count < max_c) ? target_g->view_count : max_c;
        uint16_t max_pan = (max_c > vis) ? (uint16_t)(max_c - vis) : 0u;
        if (prev_abs_age <= target_g->buf_end_age) {
          target_g->pan_offset = 0u;
        } else {
          uint32_t np = (prev_abs_age - target_g->buf_end_age + (uint32_t)new_str / 2u) / (uint32_t)new_str;
          target_g->pan_offset = (uint16_t)(np > max_pan ? max_pan : np);
        }
      }
    }
  }

  /* Dynamic Y-axis reference lines: "y": [[el_id, line_id, y_u8, style, col, lbl?, ax?, [on,gap]?], ...] */
  if (json_get_t(obj, len, "y", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[8];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 8)) != 0) {
      int32_t lid = 0, yu = 0, st = 3, ax = 0;
      if (nv < 3 || !jval_i32_in(&v[1], 0, PUI_GRAPH_MAX_YLINES - 1, &lid) ||
          !pui_json_val_int(&v[2], &yu)) continue;
      if (yu >= 255) {
        if ((uint8_t)lid < target_g->yline_count) {
          target_g->ylines[lid].label[0] = '\0';
          target_g->ylines[lid].color = PUI_COLOR_CLEAR;
          if ((uint8_t)(lid + 1) == target_g->yline_count) target_g->yline_count--;
        }
        changed = true;
        continue;
      }
      if ((uint8_t)lid >= target_g->yline_count) target_g->yline_count = (uint8_t)(lid + 1);
      pui_graph_yline_t *yl = &target_g->ylines[lid];
      yl->has_val = false;
      yl->y_norm = (uint8_t)(yu < 0 ? 0 : yu);
      if (nv >= 4 && pui_json_val_int(&v[3], &st)) {
        yl->dash = (st == 1 || st == 2) ? 0 : (st == 4 ? pui_dash_pack(1, 2) : pui_dash_pack(4, 3));
      }
      if (nv >= 5) yl->color = pui_parse_color(v[4].p, v[4].len);
      tup_str(v, nv, 5, yl->label, sizeof(yl->label));
      if (nv >= 7 && pui_json_val_int(&v[6], &ax)) yl->align_right = (ax != 0);
      if (nv >= 8 && v[7].type == PUI_J_ARR) yl->dash = parse_dash_val(&v[7], yl->dash);
      changed = true;
    }
  }

  return changed;
}

/* ---- Canonical Tuple-Array Values & Patches (`t`/`b`/`r`/`g`/`y`/`a`) ---- */
static uint8_t apply_tuple_arrays(const char *obj, size_t len, pui_screen_t *scr,
                                  pui_home_t *home, int8_t widget_idx) {
  uint8_t changed = 0;

  /* Resolve optional `"p"` screen path filter */
  char ppath[36];
  bool scr_ok = (scr != NULL && scr->kind != PUI_KIND_NONE);
  if (scr_ok && json_get_str2(obj, len, "p", "path", ppath, sizeof(ppath))) {
    if (strcmp(ppath, scr->path) != 0) scr_ok = false;
  }

  /* Resolve optional `"w":["mod","wid"]` home widget target */
  pui_jval_t warr;
  if (home && home->count > 0 && widget_idx < 0 &&
      json_get_t(obj, len, "w", PUI_J_ARR, &warr)) {
    pui_jval_t wv[2];
    char mod[16] = {0}, wid[16] = {0}, key[20] = {0};
    if (json_arr_unpack(&warr, wv, 2) == 2 &&
        pui_json_val_str(&wv[0], mod, sizeof(mod)) &&
        pui_json_val_str(&wv[1], wid, sizeof(wid))) {
      format_widget_id(key, sizeof(key), mod, wid);
      for (uint8_t i = 0; i < home->count; i++) {
        if (strcmp(home->widgets[i].id, key) == 0) {
          widget_idx = (int8_t)i;
          break;
        }
      }
      scr_ok = false; /* widget patch doesn't apply to active screen */
    }
  }

  pui_graph_t *target_g = NULL;
  if (scr_ok && scr->kind == PUI_KIND_CANVAS && scr->u.canvas.has_graph) {
    target_g = &scr->u.canvas.graph;
  }
  pui_mini_graph_t *target_mg = NULL;
  if (home && widget_idx >= 0 && widget_idx < (int8_t)home->count) {
    int8_t ms = home->widgets[widget_idx].mini_slot;
    if (ms >= 0 && ms < (int8_t)home->mini_graph_count && ms < PUI_HOME_MINI_MAX) {
      target_mg = &home->mini_graphs[ms];
    }
  }

  /* 1. `"t"`: [[el_id, text, col_or_sub?, sub?], ...] */
  bool had_widget_t0 = false;
  pui_jval_t arr_v;
  if (json_get_t(obj, len, "t", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[4];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 4)) != 0) {
      if (nv < 2) continue;
      int32_t eid_n = -1;
      char txt[36] = {0};
      pui_elem_t *el = find_scr_elem(scr_ok, scr, &v[0], &eid_n);
      pui_json_val_str(&v[1], txt, sizeof(txt));

      if (el) {
        if (el->type == PUI_EL_CARD || el->type == PUI_EL_KV ||
            (el->type == PUI_EL_BUTTON && el->t[0])) {
          copy_str(el->v, sizeof(el->v), txt);
          if (el->type == PUI_EL_BUTTON) {
            if (strcmp(el->v, "ON") == 0) el->flags |= PUI_EL_FLAG_ON;
            else if (strcmp(el->v, "OFF") == 0) el->flags &= (uint8_t)~PUI_EL_FLAG_ON;
          }
        } else {
          copy_str(el->t, sizeof(el->t), txt);
        }
        for (uint8_t k = 2; k < nv; k++) {
          if (k == 2 && v[2].type == PUI_J_NUM) {
            uint8_t c8 = pui_parse_color(v[2].p, v[2].len);
            if (el->type == PUI_EL_HEADER) { if (c8 != PUI_COLOR_WHITE) el->bg_color = c8; }
            else el->color = c8;
          } else if (v[k].type == PUI_J_STR) {
            if (el->type == PUI_EL_HEADER) pui_json_val_str(&v[k], el->v, sizeof(el->v));
            else pui_json_val_str(&v[k], el->s, sizeof(el->s));
          }
        }
        changed |= PUI_PATCH_SCREEN;
      }
      if (home && widget_idx >= 0 && widget_idx < (int8_t)home->count) {
        pui_widget_t *w = &home->widgets[widget_idx];
        char eid_s[8] = {0};
        if (eid_n < 0) pui_json_val_str(&v[0], eid_s, sizeof(eid_s));
        if (eid_n == 1 || strcmp(eid_s, "1") == 0) {
          copy_str(w->sub, sizeof(w->sub), txt);
        } else if (eid_n == 2 || strcmp(eid_s, "2") == 0) {
          copy_str(w->sub2, sizeof(w->sub2), txt);
          if (nv >= 3) val_color(&v[2], &w->sub2_color);
        } else {
          had_widget_t0 = true;
          copy_str(w->val, sizeof(w->val), txt);
          for (uint8_t k = 2; k < nv; k++) {
            if (k == 2 && v[2].type == PUI_J_NUM) w->color = pui_parse_color(v[2].p, v[2].len);
            else if (v[k].type == PUI_J_STR) pui_json_val_str(&v[k], w->sub, sizeof(w->sub));
          }
        }
        changed |= PUI_PATCH_HOME;
      }
    }
  }

  /* 2. `"b"`: [[el_id, pct, fg_col?, val_str?], ...] */
  if (json_get_t(obj, len, "b", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[4];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 4)) != 0) {
      if (nv < 2) continue;
      int32_t pct = 0;
      pui_elem_t *el = find_scr_elem(scr_ok, scr, &v[0], NULL);
      pui_json_val_int(&v[1], &pct);
      pct = clamp_i32(pct, 0, 100);

      if (el) {
        el->num = pct;
        tup_num_col(v, nv, 2, &el->color);
        tup_str(v, nv, 3, el->v, sizeof(el->v));
        changed |= PUI_PATCH_SCREEN;
      }
      if (home && widget_idx >= 0 && widget_idx < (int8_t)home->count) {
        pui_widget_t *w = &home->widgets[widget_idx];
        w->bar_pct = (int8_t)pct;
        tup_num_col(v, nv, 2, &w->color);
        if (w->style == PUI_WSTYLE_HERO_BAR) {
          tup_str(v, nv, 3, w->sub, sizeof(w->sub));
          if (!had_widget_t0 &&
              (!w->val[0] || (w->val[0] >= '0' && w->val[0] <= '9' && strchr(w->val, '%') != NULL))) {
            snprintf(w->val, sizeof(w->val), "%ld%%", (long)pct);
          }
        } else {
          if (!tup_str(v, nv, 3, w->val, sizeof(w->val)) && !w->val[0]) {
            snprintf(w->val, sizeof(w->val), "%ld%%", (long)pct);
          }
        }
        changed |= PUI_PATCH_HOME;
      }
    }
  }

  /* 3. `"r"`: [[row_idx, sub, badge?, bc?], ...] */
  if (scr_ok && scr->kind == PUI_KIND_MENU && json_get_t(obj, len, "r", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[4];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 4)) != 0) {
      int32_t ridx = -1;
      if (nv < 2 || !jval_i32_in(&v[0], 0, (int32_t)scr->u.menu.row_count - 1, &ridx)) continue;
      pui_menu_row_t *row = &scr->u.menu.rows[ridx];
      if (tup_str(v, nv, 1, row->sub, sizeof(row->sub)) |
          tup_str(v, nv, 2, row->badge, sizeof(row->badge)) |
          tup_num_col(v, nv, 3, &row->badge_color)) {
        changed |= PUI_PATCH_SCREEN;
      }
    }
  }

  /* 4 & 5. Graph patches ("g"/"gm"/"gage"/"gstr"/"gtot"/"gview"/"gpan"/"ymin"/"ymax"/"gsep"/"gy"/"gq"/"gsy"/"gss"/"y") */
  if (target_g) {
    if (pui_apply_graph_patch(obj, len, target_g)) {
      changed |= PUI_PATCH_SCREEN | PUI_PATCH_GRAPH;
    }
  } else if (target_mg && json_get_t(obj, len, "g", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[4];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 4)) != 0) {
      int32_t si = 0, repl = 0;
      int n = decode_g_tup(v, nv, PUI_MINI_SERIES - 1, &si, &repl);
      if (n < 0) continue;
      if ((uint8_t)si >= target_mg->series_count) target_mg->series_count = (uint8_t)(si + 1);
      pui_mini_series_t *ms = &target_mg->series[si];
      if (n > 0 || repl != 0) {
        push_pts_u8(ms->pts, &ms->count, PUI_MINI_PTS, s_tmp_gpts, n, repl != 0);
        changed |= PUI_PATCH_HOME;
      }
    }
  }

  /* 6. `"a"`: [[el_id, vis_0_1, text?, col?], ...] */
  if (scr_ok && scr->kind == PUI_KIND_CANVAS && json_get_t(obj, len, "a", PUI_J_ARR, &arr_v)) {
    size_t cur = 0;
    pui_jval_t v[4];
    uint8_t nv;
    while ((nv = json_tup_next(&arr_v, &cur, v, 4)) != 0) {
      if (nv < 2) continue;
      int32_t vis = 0;
      pui_elem_t *el = find_scr_elem(scr_ok, scr, &v[0], NULL);
      pui_json_val_int(&v[1], &vis);
      if (el) {
        if (vis) el->flags &= (uint8_t)~PUI_EL_FLAG_HIDDEN;
        else el->flags |= PUI_EL_FLAG_HIDDEN;
        tup_str(v, nv, 2, el->t, sizeof(el->t));
        tup_num_col(v, nv, 3, &el->bg_color);
        changed |= PUI_PATCH_SCREEN;
      }
    }
  }

  return changed;
}

uint8_t pui_apply_patch(const char *json, size_t len, pui_screen_t *scr, pui_home_t *home) {
  if (!json || len < 2) return 0;
  uint8_t changed = apply_tuple_arrays(json, len, scr, home, -1);
#if defined(PUI_HOST_TEST) || defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
  pui_jval_t ops;
  if (pui_json_get(json, len, "ops", &ops) && ops.type == PUI_J_ARR) {
    size_t cur = 0;
    pui_jval_t it;
    while (pui_json_arr_next(ops.p, ops.len, &cur, &it)) {
      if (it.type == PUI_J_OBJ) {
        changed |= apply_single_patch(it.p, it.len, scr, home);
      }
    }
  } else {
    changed |= apply_single_patch(json, len, scr, home);
  }
#endif
  return changed;
}

/* Apply a `v` live-values object (from pui.replace / pui.open / pui.tree).
 * Supports both patch-style objects (`ops`/`id`/`g`/`y`) AND map-style
 * `{"<id>": "val" | 42 | {"t":...,"v":...,"s":...,"b":...,"p":...,"c":...}}`. */
uint8_t pui_apply_values(const char *v_json, size_t v_len, pui_screen_t *scr, pui_home_t *home) {
  if (!v_json || v_len < 2) return 0;
  uint8_t changed = pui_apply_patch(v_json, v_len, scr, home);
#if defined(PUI_HOST_TEST) || defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
  size_t pos = skip_ws(v_json, v_len, 0);
  if (pos >= v_len || v_json[pos] != '{') return changed;
  pos++;

  while (pos < v_len) {
    pos = skip_ws(v_json, v_len, pos);
    if (pos >= v_len || v_json[pos] == '}') break;
    if (v_json[pos] == ',') { pos++; continue; }
    if (v_json[pos] != '"') break;

    size_t kstart = pos + 1;
    size_t kend = skip_string(v_json, v_len, pos);
    if (kend <= kstart) break;
    size_t klen = (kend - 1) - kstart;
    char key[24];
    size_t ck = klen < sizeof(key) - 1 ? klen : sizeof(key) - 1;
    memcpy(key, v_json + kstart, ck);
    key[ck] = '\0';

    pos = skip_ws(v_json, v_len, kend);
    if (pos >= v_len || v_json[pos] != ':') break;
    pos++;

    pui_jval_t val;
    pos = scan_value(v_json, v_len, pos, &val);

    /* Match against canvas elements */
    if (scr && scr->kind == PUI_KIND_CANVAS) {
      pui_canvas_t *c = &scr->u.canvas;
      for (uint8_t i = 0; i < c->elem_count; i++) {
        pui_elem_t *el = &c->elems[i];
        if (!el->id[0] || strcmp(el->id, key) != 0) continue;
        if (val.type == PUI_J_STR) {
          if (el->type == PUI_EL_TEXT || el->type == PUI_EL_HEADER ||
              el->type == PUI_EL_FOOTER || el->type == PUI_EL_ALERT) {
            pui_json_val_str(&val, el->t, sizeof(el->t));
          } else {
            pui_json_val_str(&val, el->v, sizeof(el->v));
          }
          changed |= PUI_PATCH_SCREEN;
        } else if (val.type == PUI_J_NUM) {
          int32_t n = 0;
          if (pui_json_val_int(&val, &n)) {
            el->num = n;
            changed |= PUI_PATCH_SCREEN;
          }
        } else if (val.type == PUI_J_OBJ) {
          pui_json_get_str(val.p, val.len, "t", el->t, sizeof(el->t));
          pui_json_get_str(val.p, val.len, "v", el->v, sizeof(el->v));
          pui_json_get_str(val.p, val.len, "b", el->v, sizeof(el->v));
          pui_json_get_str(val.p, val.len, "s", el->s, sizeof(el->s));
          pui_json_get_color(val.p, val.len, "c", &el->color);
          int32_t n = 0;
          if (pui_json_get_int(val.p, val.len, "v", &n) ||
              pui_json_get_int(val.p, val.len, "pct", &n)) {
            el->num = n;
          }
          changed |= PUI_PATCH_SCREEN;
        }
      }
    }

    /* Match against menu rows */
    if (scr && scr->kind == PUI_KIND_MENU) {
      pui_menu_t *m = &scr->u.menu;
      for (uint8_t i = 0; i < m->row_count; i++) {
        pui_menu_row_t *r = &m->rows[i];
        if (!r->id[0] || strcmp(r->id, key) != 0) continue;
        if (val.type == PUI_J_STR) {
          pui_json_val_str(&val, r->badge, sizeof(r->badge));
          changed |= PUI_PATCH_SCREEN;
        } else if (val.type == PUI_J_OBJ) {
          pui_json_get_str(val.p, val.len, "t", r->title, sizeof(r->title));
          pui_json_get_str(val.p, val.len, "s", r->sub, sizeof(r->sub));
          pui_json_get_str(val.p, val.len, "b", r->badge, sizeof(r->badge));
          pui_json_get_color(val.p, val.len, "c", &r->icon_color);
          pui_json_get_color(val.p, val.len, "bc", &r->badge_color);
          changed |= PUI_PATCH_SCREEN;
        }
      }
    }

    /* Match against home widgets */
    if (home && home->count > 0) {
      for (uint8_t i = 0; i < home->count; i++) {
        pui_widget_t *w = &home->widgets[i];
        if (!w->id[0] || strcmp(w->id, key) != 0) continue;
        if (val.type == PUI_J_STR) {
          pui_json_val_str(&val, w->val, sizeof(w->val));
          changed |= PUI_PATCH_HOME;
        } else if (val.type == PUI_J_NUM) {
          int32_t n = 0;
          if (pui_json_val_int(&val, &n)) {
            if (n < 0) n = 0;
            if (n > 100) n = 100;
            w->bar_pct = (int8_t)n;
            changed |= PUI_PATCH_HOME;
          }
        } else if (val.type == PUI_J_OBJ) {
          pui_json_get_str(val.p, val.len, "t", w->title, sizeof(w->title));
          pui_json_get_str(val.p, val.len, "v", w->val, sizeof(w->val));
          pui_json_get_str(val.p, val.len, "s", w->sub, sizeof(w->sub));
          pui_json_get_color(val.p, val.len, "c", &w->color);
          int32_t n = 0;
          if (pui_json_get_int(val.p, val.len, "p", &n) ||
              pui_json_get_int(val.p, val.len, "pct", &n)) {
            if (n < 0) n = 0;
            if (n > 100) n = 100;
            w->bar_pct = (int8_t)n;
          }
          changed |= PUI_PATCH_HOME;
        }
      }
    }
  }
#endif /* PUI_HOST_TEST || EMERY || GABBRO */
  return changed;
}

/* ---- Navigation Stack & Stale-Open Guard ---- */
void pui_nav_reset(pui_nav_t *nav) {
  if (!nav) return;
  memset(nav, 0, sizeof(*nav));
}

void pui_nav_push(pui_nav_t *nav, const char *path) {
  if (!nav) return;
  if (!path || !path[0]) path = "/";
  copy_str(nav->want_path, sizeof(nav->want_path), path);

  /* Root ("/") always anchors at depth 1 so it never stacks on top of a device branch */
  if (strcmp(path, "/") == 0) {
    nav->depth = 1u;
    copy_str(nav->paths[0], sizeof(nav->paths[0]), "/");
    return;
  }

  /* Unwind if path is already on the stack so cycles (graph -> opts -> info -> graph) never grow */
  for (uint8_t i = 0; i < nav->depth; i++) {
    if (strcmp(nav->paths[i], path) == 0) {
      nav->depth = (uint8_t)(i + 1u);
      return;
    }
  }

  if (nav->depth < PUI_MAX_NAV_DEPTH) {
    copy_str(nav->paths[nav->depth++], sizeof(nav->paths[0]), path);
  } else {
    for (uint8_t i = 1; i < PUI_MAX_NAV_DEPTH; i++) {
      memcpy(nav->paths[i - 1], nav->paths[i], sizeof(nav->paths[0]));
    }
    copy_str(nav->paths[PUI_MAX_NAV_DEPTH - 1], sizeof(nav->paths[0]), path);
  }
}

const char *pui_nav_pop(pui_nav_t *nav) {
  if (!nav) return NULL;
  if (nav->depth > 1u) {
    nav->depth--;
    copy_str(nav->want_path, sizeof(nav->want_path), nav->paths[nav->depth - 1u]);
    return nav->paths[nav->depth - 1u];
  }
  nav->depth = 0u;
  nav->want_path[0] = '\0';
  nav->open_rpc_id = 0u;
  return NULL;
}

bool pui_nav_accept_open(const pui_nav_t *nav, uint32_t rid, const char *path) {
  if (!nav) return true;
  if (nav->open_rpc_id != 0u && rid != 0u && rid != nav->open_rpc_id) {
    return false;
  }
  if (nav->want_path[0] && path && path[0] && strcmp(nav->want_path, path) != 0) {
    return false;
  }
  return true;
}
