#ifndef RIME_AI_CANDIDATE_MEMORY_H_
#define RIME_AI_CANDIDATE_MEMORY_H_

#include <string>

namespace aic {

// Path of the local learning/memory store inside the Rime user directory.
std::string MemoryFilePath(const std::string& user_dir);

// Records one committed text sample (called on the input/main thread). Learns
// frequent words/terms, punctuation habits, particles, English mixing and
// updates derived auto-memories in ai_memory.json.
void MemoryRecordCommit(const std::string& user_dir,
                        const std::string& pinyin,
                        const std::string& text);

// Builds the extra system-prompt block injected for a request. Returns an
// empty string when no relevant learned/manual memory exists.
std::string MemoryPromptForRequest(const std::string& user_dir,
                                   const std::string& input);

}  // namespace aic

#endif  // RIME_AI_CANDIDATE_MEMORY_H_
