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

// AI-organized user profile reflection.
struct AiReflectionJob {
  bool needed = false;
  std::string system_prompt;
  std::string user_prompt;
};

// Checks whether enough new commits accumulated and the cooldown elapsed. If
// so, reserves the attempt in ai_memory.json and fills the prompts for the
// reflection model call.
AiReflectionJob PrepareAiReflection(const std::string& user_dir,
                                    int min_commits,
                                    int interval_seconds,
                                    int max_samples);

// Parses the reflection model output (strict JSON: {"memories":[{category,
// text}]}) and replaces ai_memories in ai_memory.json. Returns false and fills
// `error` when the output is not valid, leaving the existing profile intact.
bool ApplyAiReflection(const std::string& user_dir,
                       const std::string& model_output,
                       std::string* error);

}  // namespace aic

#endif  // RIME_AI_CANDIDATE_MEMORY_H_
