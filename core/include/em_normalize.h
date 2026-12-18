// Text normalization shared by the search index builder and the device.
// A C port of reflectmaps' normalize.rs: "123 N. Main St." and "123 north
// main street" both become "123 north main street".
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EM_TOK_MAX 48

// Space-separated normalized tokens of `in` written to `out`. Returns the
// number of tokens.
int em_normalize(const char *in, char *out, int outlen);

// Splits normalized text into tokens. Returns the count.
int em_split(const char *norm, char toks[][EM_TOK_MAX], int max);

bool em_is_stop_word(const char *t);
// "123", "123a", "12-14" style house numbers.
bool em_is_house_number(const char *t);
// Allowed typo distance for a token (0 for numbers and short words).
int em_fuzzy_distance(const char *t);
// Everyday words for a category ("gas" -> "gas station", "fuel"). NULL-terminated, or NULL.
const char *const *em_category_synonyms(const char *word);
// Edit distance with adjacent transposition counted as one edit; stops early above `limit`.
int em_levenshtein(const char *a, const char *b, int limit);

#ifdef __cplusplus
}
#endif
