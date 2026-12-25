#include "LanguageRegistry.h"

// Pattern licenses and copyright notices: licenses/hyphenation.txt.

#include <algorithm>
#include <array>

#include "HyphenationCommon.h"
#include "generated/shared-patterns.h"

namespace {

// English hyphenation patterns (3/3 minimum prefix/suffix length)
LanguageHyphenator englishHyphenator(hyphenation::en_patterns, isLatinLetter, 3, 3);
LanguageHyphenator frenchHyphenator(hyphenation::fr_patterns, isLatinLetter);
LanguageHyphenator germanHyphenator(hyphenation::de_patterns, isLatinLetter);
LanguageHyphenator russianHyphenator(hyphenation::ru_patterns, isCyrillicLetter);
LanguageHyphenator spanishHyphenator(hyphenation::es_patterns, isLatinLetter);
LanguageHyphenator italianHyphenator(hyphenation::it_patterns, isLatinLetter);
LanguageHyphenator swedishHyphenator(hyphenation::sv_patterns, isLatinLetter);
LanguageHyphenator ukrainianHyphenator(hyphenation::uk_patterns, isCyrillicLetter);
LanguageHyphenator polishHyphenator(hyphenation::pl_patterns, isLatinLetter);
LanguageHyphenator finnishHyphenator(hyphenation::fi_patterns, isLatinLetter);
LanguageHyphenator portugueseHyphenator(hyphenation::pt_patterns, isLatinLetter);

using EntryArray = std::array<LanguageEntry, 11>;

const EntryArray& entries() {
  static const EntryArray kEntries = {{{"english", "en", &englishHyphenator},
                                       {"french", "fr", &frenchHyphenator},
                                       {"german", "de", &germanHyphenator},
                                       {"russian", "ru", &russianHyphenator},
                                       {"spanish", "es", &spanishHyphenator},
                                       {"italian", "it", &italianHyphenator},
                                       {"polish", "pl", &polishHyphenator},
                                       {"swedish", "sv", &swedishHyphenator},
                                       {"ukrainian", "uk", &ukrainianHyphenator},
                                       {"finnish", "fi", &finnishHyphenator},
                                       {"portuguese", "pt", &portugueseHyphenator}}};
  return kEntries;
}

}  // namespace

const LanguageHyphenator* getLanguageHyphenatorForPrimaryTag(const std::string& primaryTag) {
  const auto& allEntries = entries();
  const auto it = std::find_if(allEntries.begin(), allEntries.end(),
                               [&primaryTag](const LanguageEntry& entry) { return primaryTag == entry.primaryTag; });
  return (it != allEntries.end()) ? it->hyphenator : nullptr;
}
