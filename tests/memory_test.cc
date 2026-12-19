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
  std::printf("memory_test OK\n");
  return 0;
}
