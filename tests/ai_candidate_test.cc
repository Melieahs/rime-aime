// Headless integration harness: drives librime + the installed plugin without
// the Squirrel GUI, printing context snapshots and notifications.
//
// Configured through environment variables:
//   AIC_USER_DIR    Rime user data dir (required; contains ai_candidate.yaml)
//   AIC_SHARED_DIR  Rime shared data dir (defaults to Squirrel's SharedSupport)
//   AIC_LOG_DIR     log dir (defaults to <AIC_USER_DIR>/log)
//   AIC_SCHEMA      schema id to select (default luna_pinyin)
//   AIC_KEYS        first key sequence to type (default nihao)
//   AIC_PAUSE_MS    pump the run loop this long before typing extra keys
//   AIC_EXTRA_KEYS  optional key sequence typed after AIC_PAUSE_MS
//   AIC_WAIT_MS     how long to wait for an async refresh (default 3000)

#include <rime_api.h>

#include <CoreFoundation/CoreFoundation.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct NotifyState {
  std::mutex mu;
  std::vector<std::string> lines;
  std::atomic<int> refresh_count{0};
};

std::string Field(const char* value) { return value ? std::string(value) : ""; }

void PrintContext(RimeApi* rime, RimeSessionId session, const char* tag) {
  RIME_STRUCT(RimeContext, ctx);
  if (!rime->get_context(session, &ctx)) {
    std::printf("CTXERROR\x1f%s\n", tag);
    std::fflush(stdout);
    return;
  }
  std::string preedit = Field(ctx.composition.preedit);
  std::printf("PREEDIT\x1f%s\x1f%s\n", tag, preedit.c_str());
  for (int i = 0; i < ctx.menu.num_candidates; ++i) {
    std::printf("CAND\x1f%s\x1f%d\x1f%s\x1f%s\n", tag, i,
                Field(ctx.menu.candidates[i].text).c_str(),
                Field(ctx.menu.candidates[i].comment).c_str());
  }
  std::fflush(stdout);
  rime->free_context(&ctx);
}

void OnNotification(void* context_object,
                    RimeSessionId session_id,
                    const char* message_type,
                    const char* message_value) {
  NotifyState* state = static_cast<NotifyState*>(context_object);
  std::string line = Field(message_type) + "\x1f" + Field(message_value);
  {
    std::lock_guard<std::mutex> lock(state->mu);
    state->lines.push_back(line);
  }
  std::printf("NOTIFY\x1f%s\x1f%s\n", Field(message_type).c_str(),
              Field(message_value).c_str());
  std::fflush(stdout);
  if (message_type && std::strcmp(message_type, "property") == 0 &&
      message_value &&
      std::strncmp(message_value, "_refresh_ui=", 12) == 0) {
    state->refresh_count.fetch_add(1);
  }
}

void Pump(std::chrono::milliseconds duration) {
  const auto deadline = std::chrono::steady_clock::now() + duration;
  while (std::chrono::steady_clock::now() < deadline) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

}  // namespace

int main() {
  const char* user_dir = std::getenv("AIC_USER_DIR");
  const char* shared_dir = std::getenv("AIC_SHARED_DIR");
  const char* log_dir = std::getenv("AIC_LOG_DIR");
  const char* schema = std::getenv("AIC_SCHEMA");
  const char* keys = std::getenv("AIC_KEYS");
  const char* extra_keys = std::getenv("AIC_EXTRA_KEYS");
  const char* pause_ms_env = std::getenv("AIC_PAUSE_MS");
  const char* wait_ms_env = std::getenv("AIC_WAIT_MS");

  if (!user_dir) {
    std::fprintf(stderr, "AIC_USER_DIR is required\n");
    return 2;
  }
  if (!shared_dir) {
    shared_dir = "/Library/Input Methods/Squirrel.app/Contents/SharedSupport";
  }
  if (!schema) schema = "rime_aime";
  if (!keys) keys = "nihao";
  int pause_ms = pause_ms_env ? std::atoi(pause_ms_env) : 0;
  int wait_ms = wait_ms_env ? std::atoi(wait_ms_env) : 3000;

  std::string log_dir_storage;
  if (!log_dir) {
    log_dir_storage = std::string(user_dir) + "/log";
    log_dir = log_dir_storage.c_str();
  }

  RimeApi* rime = rime_get_api();
  if (!rime) {
    std::fprintf(stderr, "rime_get_api failed\n");
    return 2;
  }

  RIME_STRUCT(RimeTraits, traits);
  traits.shared_data_dir = shared_dir;
  traits.user_data_dir = user_dir;
  traits.log_dir = log_dir;
  traits.distribution_name = "RimeAICandidateTest";
  traits.distribution_code_name = "ai-candidate-test";
  traits.distribution_version = "0.1";
  traits.app_name = "rime.rime_aime_test";
  rime->setup(&traits);

  NotifyState notify_state;
  rime->set_notification_handler(&OnNotification, &notify_state);

  rime->initialize(nullptr);
  if (rime->start_maintenance(True)) {
    rime->join_maintenance_thread();
  }

  RimeSessionId session = rime->create_session();
  if (!session) {
    std::fprintf(stderr, "create_session failed\n");
    return 3;
  }
  if (!rime->select_schema(session, schema)) {
    std::fprintf(stderr, "select_schema failed: %s\n", schema);
    rime->destroy_session(session);
    rime->finalize();
    return 3;
  }

  rime->simulate_key_sequence(session, keys);
  PrintContext(rime, session, "initial");

  if (pause_ms > 0) {
    Pump(std::chrono::milliseconds(pause_ms));
  }
  if (extra_keys && *extra_keys) {
    rime->simulate_key_sequence(session, extra_keys);
    PrintContext(rime, session, "after_extra");
  }

  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(wait_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
    if (notify_state.refresh_count.load() > 0) {
      // Let Squirrel-style notification handling settle.
      Pump(std::chrono::milliseconds(80));
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  PrintContext(rime, session, "final");

  // Optional commit step (e.g. "{space}") to exercise OnCommit/learning.
  const char* commit_keys = std::getenv("AIC_COMMIT_KEYS");
  if (commit_keys && *commit_keys) {
    rime->simulate_key_sequence(session, commit_keys);
    long wait_commit_ms = 0;
    if (const char* env = std::getenv("AIC_COMMIT_WAIT_MS")) {
      wait_commit_ms = std::atol(env);
    }
    if (wait_commit_ms > 0) {
      Pump(std::chrono::milliseconds(wait_commit_ms));
    }
  }

  rime->destroy_session(session);
  rime->finalize();
  return 0;
}
