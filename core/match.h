// The relevance gate: which names a query admits, and in what order.
// Ported from Filet's SEARCH.md section 14.4. The gate decides membership,
// the rank only orders, and scattered letters alone never admit a name.
#pragma once
#include <string>
#include <string_view>

namespace core {

// Lower-cased, with accents removed, so "resume" finds "Résumé".
std::string fold(std::string_view utf8);

enum class Rank : unsigned char { Exact, Prefix, WordStart, Contains, Acronym, Typo, None };

// `word` must already be folded. `name` is the original name.
// `ascii` says the name holds only ASCII, which takes the fast path.
Rank judge(std::string_view word, std::string_view name, bool ascii, bool typos);

// Finds an ASCII-folded word in an ASCII name without allocating.
size_t findNoCase(std::string_view name, std::string_view foldedWord, size_t from = 0);

// `*` is any run of characters and `?` is one. Both sides must be folded.
bool glob(std::string_view pattern, std::string_view name);

}  // namespace core
