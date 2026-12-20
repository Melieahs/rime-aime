#ifndef RIME_AI_CANDIDATE_CONFIG_H_
#define RIME_AI_CANDIDATE_CONFIG_H_

#include <string>

namespace aic {

struct AiConfig {
  // Whether the plugin is active. A missing or invalid configuration also
  // results in enabled == false (see error).
  bool enabled = false;

  // "openai" (OpenAI-compatible chat completions) or "anthropic".
  std::string provider = "openai";
  std::string api_url;
  std::string api_key;
  std::string model;

  // Trigger timing.
  int debounce_ms = 250;
  int min_input_length = 2;
  int max_input_length = 120;

  // Candidate placement. "first" puts the AI result at the top of the list;
  // "last" gives it a very low quality so it sinks below dictionary entries.
  std::string position = "first";
  int result_count = 1;  // 1..9 AI candidates produced per request
  int multi_min_input_length = 12;  // shorter pinyin -> only the top candidate
  double quality = 1000000.0;
  std::string comment = "✨ AI";

  // Request parameters.
  int timeout_ms = 15000;
  int connect_timeout_ms = 4000;
  int max_tokens = 80;
  double temperature = 0.2;  // negative value omits the parameter
  // OpenAI-compatible reasoning controls.
  // thinking: empty/"auto" = auto (disabled for DeepSeek), "disabled"/"off",
  // "enabled"/"on". reasoning_effort is sent when thinking is enabled.
  std::string thinking;
  std::string reasoning_effort;
  int context_chars = 24;    // trailing committed text sent as context; 0 = off
  int max_output_chars = 120;

  // An empty system_prompt uses DefaultSystemPrompt().
  std::string system_prompt;

  // Write verbose request/response lines to <user_dir>/ai_candidate.log.
  bool debug = false;

  // Learn local preferences/terms from committed text (ai_memory.json).
  bool auto_learn = true;
  // Periodically let the model organize recent typing samples into a concise
  // profile (ai_memories in ai_memory.json).
  bool ai_profile = true;
  int ai_profile_min_commits = 20;
  int ai_profile_interval_minutes = 30;

  // Human-readable reason when the configuration could not be used.
  std::string error;

  bool IsAnthropic() const { return provider == "anthropic"; }
};

// Default prompt used when config does not set `system_prompt`.
const std::string& DefaultSystemPrompt();

// Resolves the Rime user data directory (e.g. ~/Library/Rime).
std::string ResolveUserDataDir();

// Loads <user_dir>/ai_candidate.yaml. Never throws; on error returns a config
// with enabled == false and `error` populated.
AiConfig LoadConfigFromUserDir(const std::string& user_dir);

}  // namespace aic

#endif  // RIME_AI_CANDIDATE_CONFIG_H_
