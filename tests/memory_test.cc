// Headless unit test for the local learning/memory store.
#include "../src/memory.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: memory_test <user_dir>\n");
    return 2;
  }
  const std::string dir = argv[1];

  // Simulate committed text (pinyin, committed text).
  const char* samples[][2] = {
      {"zhetian", "遮天"},
      {"zhetian", "遮天"},
      {"wobuzhidao", "我不知道。"},
      {"wobuzhidao", "我不知道。"},
      {"jiandanzuoyici", "简单做一次"},
      {"nihaozheshishenme", "你好这是什么"},
      {"jintiantianqihenhao", "今天天气很好"},
      {"wozaikanzhetian", "我在看遮天"},
  };
  for (const auto& sample : samples) {
    aic::MemoryRecordCommit(dir, sample[0], sample[1]);
  }

  // File must exist and be valid enough to contain the learned term.
  std::ifstream stream(dir + "/ai_memory.json");
  if (!stream) {
    std::fprintf(stderr, "ai_memory.json was not created\n");
    return 1;
  }
  std::string content((std::istreambuf_iterator<char>(stream)),
                      std::istreambuf_iterator<char>());
  if (content.find("遮天") == std::string::npos ||
      content.find("zhetian") == std::string::npos) {
    std::fprintf(stderr, "learned term missing in ai_memory.json\n%s\n",
                 content.c_str());
    return 1;
  }
  if (content.find("auto_memories") == std::string::npos) {
    std::fprintf(stderr, "auto_memories missing\n");
    return 1;
  }

  // Matching pinyin must inject the learned term.
  const std::string p1 =
      aic::MemoryPromptForRequest(dir, "wozaikanzhetian");
  if (p1.find("遮天") == std::string::npos ||
      p1.find("zhetian") == std::string::npos ||
      p1.find("优先词库") == std::string::npos) {
    std::fprintf(stderr, "term prompt injection failed:\n%s\n", p1.c_str());
    return 1;
  }

  // Unrelated input should still get auto-style memories (punctuation etc.).
  const std::string p2 = aic::MemoryPromptForRequest(dir, "suibianxie");
  if (p2.find("用户记忆与词库") == std::string::npos ||
      p2.find("句末") == std::string::npos) {
    std::fprintf(stderr, "auto memory prompt injection failed:\n%s\n",
                 p2.c_str());
    return 1;
  }
  if (p2.find("优先词库") != std::string::npos) {
    std::fprintf(stderr, "unrelated term should not be injected:\n%s\n",
                 p2.c_str());
    return 1;
  }
  // --- AI reflection: threshold, cooldown, JSON parsing/filtering ---
  auto job = aic::PrepareAiReflection(dir, 20, 0, 40);
  if (job.needed) {
    std::fprintf(stderr, "reflection should wait for min_commits\n");
    return 1;
  }
  job = aic::PrepareAiReflection(dir, 5, 0, 40);
  if (!job.needed || job.user_prompt.find("最近上屏记录") == std::string::npos ||
      job.user_prompt.find("遮天") == std::string::npos ||
      job.system_prompt.find("memories") == std::string::npos) {
    std::fprintf(stderr, "reflection job missing evidence/prompt\n");
    return 1;
  }
  // New commit soon after reservation must respect the cooldown interval.
  aic::MemoryRecordCommit(dir, "ceshi", "测试");
  job = aic::PrepareAiReflection(dir, 1, 3600, 40);
  if (job.needed) {
    std::fprintf(stderr, "reflection cooldown not respected\n");
    return 1;
  }

  std::string err;
  if (aic::ApplyAiReflection(dir, "not json at all", &err)) {
    std::fprintf(stderr, "invalid reflection output accepted\n");
    return 1;
  }
  const std::string reflection =
      "```json\n"
      "{\"memories\":["
      "{\"category\":\"表达口吻\",\"text\":\"表达简洁直接，常用“说实话”作转折\"},"
      "{\"category\":\"未知类别\",\"text\":\"应被丢弃\"},"
      "{\"category\":\"标点习惯\",\"text\":\"句末通常不加标点\"},"
      "{\"category\":\"标点习惯\",\"text\":\"句末通常不加标点\"},"
      "{\"category\":\"常用词\",\"text\":\"经常提到《遮天》\"}]}\n"
      "```";
  if (!aic::ApplyAiReflection(dir, reflection, &err)) {
    std::fprintf(stderr, "valid reflection rejected: %s\n", err.c_str());
    return 1;
  }
  const std::string p3 = aic::MemoryPromptForRequest(dir, "suibianxie");
  if (p3.find("表达简洁直接") == std::string::npos ||
      p3.find("经常提到《遮天》") == std::string::npos) {
    std::fprintf(stderr, "ai_memories not injected:\n%s\n", p3.c_str());
    return 1;
  }
  if (p3.find("未知类别") != std::string::npos) {
    std::fprintf(stderr, "invalid category not filtered:\n%s\n", p3.c_str());
    return 1;
  }
  // AI profile replaces the local auto profile in the prompt.
  if (p3.find("自动画像") != std::string::npos ||
      p3.find("根据已上屏") != std::string::npos) {
    std::fprintf(stderr, "auto_memories should yield to ai_memories:\n%s\n",
                 p3.c_str());
    return 1;
  }
  std::printf("memory_test OK\n");
  return 0;
}
