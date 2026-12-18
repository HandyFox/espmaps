#include "em_normalize.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const STOP_WORDS[] = {"the", "of", "in", "near", "at", "a", "an", "and", "by", "on", "to", NULL};

typedef struct {
    const char *abbr, *full;
} abbr_t;

static const abbr_t ABBR[] = {
    {"st", "street"},      {"str", "street"},       {"ave", "avenue"},        {"av", "avenue"},
    {"avn", "avenue"},     {"rd", "road"},          {"dr", "drive"},          {"blvd", "boulevard"},
    {"ln", "lane"},        {"ct", "court"},         {"pl", "place"},          {"pkwy", "parkway"},
    {"pky", "parkway"},    {"hwy", "highway"},      {"cir", "circle"},        {"ter", "terrace"},
    {"terr", "terrace"},   {"trl", "trail"},        {"sq", "square"},         {"expy", "expressway"},
    {"fwy", "freeway"},    {"tpke", "turnpike"},    {"aly", "alley"},         {"crk", "creek"},
    {"hts", "heights"},    {"jct", "junction"},     {"mtn", "mountain"},      {"pt", "point"},
    {"rdg", "ridge"},      {"spg", "spring"},       {"spgs", "springs"},      {"sta", "station"},
    {"vly", "valley"},     {"vlg", "village"},      {"xing", "crossing"},     {"n", "north"},
    {"s", "south"},        {"e", "east"},           {"w", "west"},            {"ne", "northeast"},
    {"nw", "northwest"},   {"se", "southeast"},     {"sw", "southwest"},      {"mt", "mount"},
    {"ft", "fort"},        {"ste", "suite"},        {"apt", "apartment"},     {"bldg", "building"},
    {"fl", "floor"},       {"univ", "university"},  {"ctr", "center"},        {"cntr", "center"},
    {"centre", "center"},  {"hosp", "hospital"},    {"intl", "international"}, {"natl", "national"},
    {"twp", "township"},   {"sr", "state route"},   {"cr", "county road"},    {"co rd", "county road"},
    {"i", "interstate"},   {"&", "and"},            {NULL, NULL},
};

// ASCII folding for common Latin letters with accents (U+00C0..U+017F).
// Writes the replacement to `out` (up to 2 chars + NUL).
static void fold_cp(uint32_t cp, char out[3]) {
    static const char *const latin1[64] = {
        "A", "A", "A", "A", "A", "A", "AE", "C", "E", "E", "E", "E", "I", "I", "I", "I",   // C0
        "D", "N", "O", "O", "O", "O", "O", " ", "O", "U", "U", "U", "U", "Y", "TH", "ss",  // D0
        "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",   // E0
        "d", "n", "o", "o", "o", "o", "o", " ", "o", "u", "u", "u", "u", "y", "th", "y",   // F0
    };
    // U+0100..U+017F, '?' marks the two-letter ones handled below.
    static const char ext[129] =
        "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIi??JjKkkLlLlLlLlLlNnNnNnnNnOoOoOo??"
        "RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    out[0] = ' ';
    out[1] = 0;
    out[2] = 0;
    if (cp >= 0xC0 && cp <= 0xFF) {
        strcpy(out, latin1[cp - 0xC0]);
    } else if (cp >= 0x100 && cp <= 0x17F) {
        char c = ext[cp - 0x100];
        if (c != '?') {
            out[0] = c;
        } else if (cp == 0x132 || cp == 0x133) {
            out[0] = cp == 0x132 ? 'I' : 'i';
            out[1] = cp == 0x132 ? 'J' : 'j';
        } else {
            out[0] = cp == 0x152 ? 'O' : 'o';
            out[1] = cp == 0x152 ? 'E' : 'e';
        }
    } else if (cp == 0x2018 || cp == 0x2019 || cp == 0x02BC) {
        out[0] = '\'';
    }
}

// UTF-8 -> lowercase ASCII with apostrophes dropped, '&' spaced out and
// other punctuation turned into spaces.
static int clean(const char *in, char *out, int outlen) {
    const unsigned char *p = (const unsigned char *)in;
    int n = 0;
#define PUT(c)                              \
    do {                                    \
        if (n < outlen - 1) out[n++] = (c); \
    } while (0)
    while (*p) {
        uint32_t cp;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            p += 4;
        } else {
            p++;
            continue;
        }
        char tmp[3] = {0, 0, 0};
        if (cp < 0x80) tmp[0] = (char)cp;
        else fold_cp(cp, tmp);
        const char *s = tmp;
        for (; *s; s++) {
            unsigned char c = (unsigned char)*s;
            if (isalnum(c)) PUT((char)tolower(c));
            else if (c == '\'' || c == '`') {
                // joiner: dropped
            } else if (c == '&') {
                PUT(' ');
                PUT('&');
                PUT(' ');
            } else PUT(' ');
        }
    }
    out[n] = 0;
#undef PUT
    return n;
}

static const char *expand(const char *t) {
    for (const abbr_t *a = ABBR; a->abbr; a++)
        if (strcmp(a->abbr, t) == 0) return a->full;
    return NULL;
}

int em_normalize(const char *in, char *out, int outlen) {
    char buf[1024];
    clean(in, buf, sizeof buf);
    // raw tokens
    char *raw[128];
    int nraw = 0;
    char *save = NULL;
    for (char *t = strtok_r(buf, " ", &save); t && nraw < 128; t = strtok_r(NULL, " ", &save)) raw[nraw++] = t;
    int n = 0, ntok = 0;
    out[0] = 0;
#define APPEND(s)                                         \
    do {                                                  \
        const char *s_ = (s);                             \
        int l_ = (int)strlen(s_);                         \
        if (n + l_ + 2 < outlen) {                        \
            if (n) out[n++] = ' ';                        \
            memcpy(out + n, s_, l_);                      \
            n += l_;                                      \
            out[n] = 0;                                   \
        }                                                 \
    } while (0)
    for (int i = 0; i < nraw; i++) {
        if (i + 1 < nraw) {
            char pair[100];
            snprintf(pair, sizeof pair, "%s %s", raw[i], raw[i + 1]);
            const char *f = expand(pair);
            if (f) {
                APPEND(f);
                ntok += 1 + (strchr(f, ' ') != NULL);
                i++;
                continue;
            }
        }
        const char *f = expand(raw[i]);
        APPEND(f ? f : raw[i]);
        ntok += 1 + (f && strchr(f, ' ') != NULL);
    }
#undef APPEND
    return ntok;
}

int em_split(const char *norm, char toks[][EM_TOK_MAX], int max) {
    int n = 0;
    const char *p = norm;
    while (*p && n < max) {
        while (*p == ' ') p++;
        if (!*p) break;
        int l = 0;
        while (p[l] && p[l] != ' ') l++;
        int c = l < EM_TOK_MAX - 1 ? l : EM_TOK_MAX - 1;
        memcpy(toks[n], p, c);
        toks[n][c] = 0;
        n++;
        p += l;
    }
    return n;
}

bool em_is_stop_word(const char *t) {
    for (int i = 0; STOP_WORDS[i]; i++)
        if (strcmp(STOP_WORDS[i], t) == 0) return true;
    return false;
}

bool em_is_house_number(const char *t) {
    if (!isdigit((unsigned char)t[0])) return false;
    int d = 0;
    while (isdigit((unsigned char)t[d])) d++;
    int len = (int)strlen(t);
    return d >= 1 && d <= 6 && len - d <= 1;
}

int em_fuzzy_distance(const char *t) {
    int len = 0;
    for (const char *p = t; *p; p++, len++)
        if (isdigit((unsigned char)*p)) return 0;
    if (len <= 3) return 0;
    if (len <= 7) return 1;
    return 2;
}

const char *const *em_category_synonyms(const char *w) {
    static const char *const gas[] = {"gas station", "fuel", NULL};
    static const char *const coffee[] = {"coffee", "cafe", NULL};
    static const char *const er[] = {"emergency room", "hospital", NULL};
    static const char *const grocery[] = {"grocery", "supermarket", NULL};
    static const char *const pharmacy[] = {"pharmacy", "drugstore", NULL};
    static const char *const hotel[] = {"hotel", "motel", "lodging", NULL};
    static const char *const food[] = {"restaurant", "eatery", "food", NULL};
    static const char *const atm[] = {"atm", "bank", NULL};
    static const char *const doctor[] = {"doctor", "clinic", "medical", NULL};
    static const char *const vet[] = {"veterinarian", "vet", NULL};
    static const char *const bar[] = {"bar", "pub", NULL};
    static const struct {
        const char *w;
        const char *const *syn;
    } T[] = {
        {"gas", gas},         {"fuel", gas},          {"petrol", gas},       {"coffee", coffee},
        {"cafe", coffee},     {"er", er},             {"grocery", grocery},  {"groceries", grocery},
        {"supermarket", grocery}, {"pharmacy", pharmacy}, {"drugstore", pharmacy}, {"hotel", hotel},
        {"motel", hotel},     {"lodging", hotel},     {"food", food},        {"restaurant", food},
        {"restaurants", food}, {"eat", food},         {"atm", atm},          {"doctor", doctor},
        {"clinic", doctor},   {"vet", vet},           {"bar", bar},          {"pub", bar},
    };
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++)
        if (strcmp(T[i].w, w) == 0) return T[i].syn;
    return NULL;
}

int em_levenshtein(const char *a, const char *b, int limit) {
    int n = (int)strlen(a), m = (int)strlen(b);
    if (n > 40 || m > 40) return limit + 1;
    if (abs(n - m) > limit) return limit + 1;
    int d[41][41];
    for (int i = 0; i <= n; i++) d[i][0] = i;
    for (int j = 0; j <= m; j++) d[0][j] = j;
    for (int i = 1; i <= n; i++) {
        int rowmin = 1 << 20;
        for (int j = 1; j <= m; j++) {
            int cost = a[i - 1] != b[j - 1];
            int v = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < v) v = d[i][j - 1] + 1;
            if (d[i - 1][j - 1] + cost < v) v = d[i - 1][j - 1] + cost;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && d[i - 2][j - 2] + 1 < v)
                v = d[i - 2][j - 2] + 1;
            d[i][j] = v;
            if (v < rowmin) rowmin = v;
        }
        if (rowmin > limit) return limit + 1;
    }
    return d[n][m];
}
