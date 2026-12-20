// librime dynamic plugin: shows an LLM-generated sentence candidate directly
// in the Squirrel candidate list while typing pinyin.
//
// Flow:
//   main thread  : Translator::Query() -> Session::Query() schedules a
//                  debounced request and returns a cached result if ready.
//   worker thread: waits for the debounce deadline, calls the configured
//                  HTTP API, stores the result and asks the main queue to
//                  refresh the composition.
//   main thread  : Context::RefreshNonConfirmedComposition() triggers
//                  Engine::Compose() -> translator yields the AI candidate;
//                  setting the reserved `_refresh_ui` property tells Squirrel
//                  to pull the context again and redraw the candidate panel.

#include <rime_api.h>

#include <rime/candidate.h>
#include <rime/common.h>
#include <rime/component.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/registry.h>
#include <rime/segmentation.h>
#include <rime/ticket.h>
#include <rime/translation.h>
#include <rime/translator.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef __APPLE__
#include <dispatch/dispatch.h>
#endif

#include "config.h"
#include "http.h"
#include "json.h"
#include "memory.h"
#include "squirrel_refresh.h"

namespace aic {

using Clock = std::chrono::steady_clock;

namespace {

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------

std::string TrimAscii(const std::string& input) {
  size_t begin = 0;
  while (begin < input.size() &&
         std::isspace(static_cast<unsigned char>(input[begin]))) {
    ++begin;
  }
  size_t end = input.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(input[end - 1]))) {
    --end;
  }
  return input.substr(begin, end - begin);
}

std::string CollapseWhitespace(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  bool pending_space = false;
  for (unsigned char c : input) {
    if (std::isspace(c)) {
      if (!out.empty()) {
        pending_space = true;
      }
      continue;
    }
    if (pending_space) {
      out.push_back(' ');
      pending_space = false;
    }
    out.push_back(static_cast<char>(c));
  }
  return out;
}

size_t Utf8CharLength(unsigned char lead) {
  if ((lead & 0x80) == 0) return 1;
  if ((lead & 0xE0) == 0xC0) return 2;
  if ((lead & 0xF0) == 0xE0) return 3;
  if ((lead & 0xF8) == 0xF0) return 4;
  return 1;
}

int Utf8Length(const std::string& text) {
  int count = 0;
  size_t i = 0;
  while (i < text.size()) {
    size_t step = Utf8CharLength(static_cast<unsigned char>(text[i]));
    i += std::max<size_t>(1, step);
    ++count;
  }
  return count;
}

std::string Utf8Tail(const std::string& text, int max_chars) {
  if (max_chars <= 0 || text.empty()) {
    return std::string();
  }
  int count = 0;
  size_t i = text.size();
  while (i > 0 && count < max_chars) {
    size_t j = i - 1;
    while (j > 0 && (static_cast<unsigned char>(text[j]) & 0xC0) == 0x80) {
      --j;
    }
    i = j;
    ++count;
  }
  return text.substr(i);
}

std::string Utf8Head(const std::string& text, int max_chars) {
  if (max_chars <= 0 || text.empty()) {
    return std::string();
  }
  int count = 0;
  size_t i = 0;
  while (i < text.size() && count < max_chars) {
    size_t step = Utf8CharLength(static_cast<unsigned char>(text[i]));
    i += std::max<size_t>(1, step);
    ++count;
  }
  if (i > text.size()) {
    i = text.size();
  }
  return text.substr(0, i);
}

std::string Snippet(const std::string& text, size_t max_bytes) {
  std::string collapsed = CollapseWhitespace(text);
  if (collapsed.size() <= max_bytes) {
    return collapsed;
  }
  return collapsed.substr(0, max_bytes) + "...";
}

int64_t FileMtimeNs(const std::string& path) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0) {
    return 0;
  }
#if defined(__APPLE__)
  return static_cast<int64_t>(st.st_mtimespec.tv_sec) * 1000000000LL +
         st.st_mtimespec.tv_nsec;
#else
  return static_cast<int64_t>(st.st_mtim.tv_sec) * 1000000000LL +
         st.st_mtim.tv_nsec;
#endif
}

std::string NowString() {
  std::time_t now = std::time(nullptr);
  std::tm tm_value;
  localtime_r(&now, &tm_value);
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &tm_value);
  return std::string(buffer);
}

// ---------------------------------------------------------------------------
// File logger (errors always; details only when `debug: true`)
// ---------------------------------------------------------------------------

class FileLogger {
 public:
  FileLogger(std::string user_dir, bool debug)
      : path_(std::move(user_dir) + "/ai_candidate.log"), debug_(debug) {}

  void SetDebug(bool debug) {
    std::lock_guard<std::mutex> lock(mu_);
    debug_ = debug;
  }

  void Error(const std::string& message) { Write("ERROR", message); }

  void Debug(const std::string& message) { Write("DEBUG", message); }

 private:
  void Write(const char* level, const std::string& message) {
    std::lock_guard<std::mutex> lock(mu_);
    if (std::strcmp(level, "DEBUG") == 0 && !debug_) {
      return;
    }
    // Keep the log bounded: rotate once when it grows past 2 MB.
    struct stat st;
    if (stat(path_.c_str(), &st) == 0 && st.st_size > 2 * 1024 * 1024) {
      const std::string rotated = path_ + ".1";
      std::remove(rotated.c_str());
      std::rename(path_.c_str(), rotated.c_str());
    }
    std::ofstream out(path_, std::ios::app);
    if (!out) {
      return;
    }
    out << "[" << NowString() << "] [" << level << "] " << message << "\n";
  }

  std::mutex mu_;
  std::string path_;
  bool debug_;
};

// ---------------------------------------------------------------------------
// Output cleanup and validation
// ---------------------------------------------------------------------------

bool HasPrefix(const std::string& text, const std::string& prefix) {
  return text.size() >= prefix.size() &&
         text.compare(0, prefix.size(), prefix) == 0;
}

bool HasSuffix(const std::string& text, const std::string& suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string CleanOutput(const std::string& raw, int max_chars) {
  std::string text = CollapseWhitespace(TrimAscii(raw));
  if (text.empty()) {
    return std::string();
  }

  // Models occasionally wrap their answer in a fenced code block.
  if (HasPrefix(text, "```")) {
    size_t newline = text.find('\n');
    text = newline == std::string::npos ? std::string()
                                        : text.substr(newline + 1);
    text = TrimAscii(text);
    if (HasSuffix(text, "```")) {
      text = TrimAscii(text.substr(0, text.size() - 3));
    }
  }

  // Strip a single pair of wrapping quotes.
  static const char* const kQuotePairs[][2] = {
      {"\"", "\""}, {"'", "'"}, {"“", "”"}, {"「", "」"}, {"『", "』"}};
  for (const auto& pair : kQuotePairs) {
    std::string open(pair[0]);
    std::string close(pair[1]);
    if (HasPrefix(text, open) && HasSuffix(text, close) &&
        text.size() > open.size() + close.size()) {
      text = TrimAscii(text.substr(open.size(),
                                   text.size() - open.size() - close.size()));
      break;
    }
  }

  text = CollapseWhitespace(text);
  return Utf8Head(text, max_chars);
}

bool IsAsciiSpace(char c) {
  return std::isspace(static_cast<unsigned char>(c)) != 0;
}

std::string StripListMarker(const std::string& input) {
  std::string line = TrimAscii(input);
  if (line.empty()) {
    return line;
  }
  static const char* const kBullets[] = {"- ", "* ", "• ", "· ", "－ "};
  for (const char* bullet : kBullets) {
    std::string prefix(bullet);
    if (HasPrefix(line, prefix)) {
      return TrimAscii(line.substr(prefix.size()));
    }
  }

  static const char* const kNumberSuffixes[] = {".", "、", "．", ")", "）",
                                                ":", "："};
  // Plain "1. text" / "1、text" / "1) text".
  size_t digits_end = 0;
  while (digits_end < line.size() && line[digits_end] >= '0' &&
         line[digits_end] <= '9') {
    ++digits_end;
  }
  if (digits_end > 0) {
    std::string tail = line.substr(digits_end);
    for (const char* suffix : kNumberSuffixes) {
      std::string marker(suffix);
      if (HasPrefix(tail, marker)) {
        std::string rest = tail.substr(marker.size());
        if (rest.empty() || IsAsciiSpace(rest[0])) {
          return TrimAscii(rest);
        }
      }
    }
  }

  // Parenthesised "(1) text" / "（1）text".
  bool parenthesised = false;
  size_t pos = 0;
  if (HasPrefix(line, "(")) {
    parenthesised = true;
    pos = 1;
  } else if (HasPrefix(line, "（")) {
    parenthesised = true;
    pos = std::string("（").size();
  }
  if (parenthesised) {
    size_t begin = pos;
    while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
      ++pos;
    }
    if (pos > begin) {
      std::string tail = line.substr(pos);
      const char* closer = HasPrefix(tail, ")")
                               ? ")"
                               : (HasPrefix(tail, "）") ? "）" : nullptr);
      if (closer) {
        std::string rest = tail.substr(std::string(closer).size());
        if (rest.empty() || IsAsciiSpace(rest[0]) || HasPrefix(rest, "、") ||
            HasPrefix(rest, ".") || HasPrefix(rest, "．")) {
          rest = TrimAscii(rest);
          if (HasPrefix(rest, "、") || HasPrefix(rest, ".") ||
              HasPrefix(rest, "．")) {
            rest = TrimAscii(rest.substr(HasPrefix(rest, "、")
                                             ? std::string("、").size()
                                             : 1));
          }
          return rest;
        }
      }
    }
  }
  return line;
}

std::string DedupeKey(const std::string& text);

std::vector<std::string> SplitCandidates(const std::string& raw,
                                         int wanted,
                                         int max_chars) {
  std::vector<std::string> out;
  if (wanted <= 1) {
    if (raw.find('\n') != std::string::npos) {
      std::istringstream lines(raw);
      std::string line;
      while (std::getline(lines, line)) {
        std::string cleaned = CleanOutput(StripListMarker(line), max_chars);
        if (!cleaned.empty()) {
          out.push_back(std::move(cleaned));
          return out;
        }
      }
      return out;
    }
    std::string text = CleanOutput(raw, max_chars);
    if (!text.empty()) {
      out.push_back(std::move(text));
    }
    return out;
  }

  std::string body = TrimAscii(raw);
  // Strip a wrapping code fence while preserving line breaks.
  if (HasPrefix(body, "```")) {
    size_t newline = body.find('\n');
    body = newline == std::string::npos ? std::string()
                                        : body.substr(newline + 1);
    body = TrimAscii(body);
    if (HasSuffix(body, "```")) {
      body = TrimAscii(body.substr(0, body.size() - 3));
    }
  }

  std::unordered_set<std::string> seen;
  auto add = [&](const std::string& raw_candidate) {
    if (static_cast<int>(out.size()) >= wanted) {
      return;
    }
    std::string cleaned =
        CleanOutput(StripListMarker(raw_candidate), max_chars);
    std::string dedupe_key = DedupeKey(cleaned);
    if (cleaned.empty() || dedupe_key.empty() ||
        !seen.insert(dedupe_key).second) {
      return;
    }
    out.push_back(std::move(cleaned));
  };

  // Some models ignore the "one per line" instruction and return a JSON
  // string array; accept that as well.
  if (HasPrefix(body, "[")) {
    JsonValue root;
    if (ParseJson(body, &root) && root.IsArray()) {
      for (const JsonValue& item : root.array_value) {
        if (item.IsString()) {
          add(item.string_value);
        }
      }
    }
  }

  if (out.empty()) {
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line)) {
      add(line);
      if (static_cast<int>(out.size()) >= wanted) {
        break;
      }
    }
  }

  if (out.empty()) {
    std::string fallback = CleanOutput(raw, max_chars);
    if (!fallback.empty()) {
      out.push_back(std::move(fallback));
    }
  }
  return out;
}

int EffectiveResultCount(const AiConfig& cfg, const std::string& input) {
  int count = cfg.result_count;
  if (count > 1 && cfg.multi_min_input_length > 0 &&
      static_cast<int>(input.size()) < cfg.multi_min_input_length) {
    return 1;
  }
  return count;
}

std::string SystemPromptFor(const AiConfig& cfg, int wanted_count) {
  if (wanted_count <= 1) {
    return cfg.system_prompt +
           "\n输出格式：只输出一个最佳候选，不要编号、引号或解释。";
  }
  return cfg.system_prompt + "\n输出格式：请给出最多 " +
         std::to_string(wanted_count) +
         " 个真正合理且互不相同的候选，按推荐程度从高到低排列，每行一个；"
         "如果不足 " +
         std::to_string(wanted_count) +
         " 个自然候选，宁可少给，也不要为凑数生造词语或只换同音字。不要编号、"
         "不要引号、不要解释。";
}

// Removes whitespace and punctuation so near-duplicate model outputs such as
// "你好这是什么" and "你好，这是什么" collapse to one candidate.
std::string DedupeKey(const std::string& text) {
  static const char* const kIgnored[] = {
      "，", "。", "、", "；", "：", "！", "？", "“", "”", "‘", "’",
      "（", "）", "「", "」", "『", "』", ",", ".", ";", ":", "!", "?",
      "\"", "'", "(", ")"};
  std::string out;
  for (size_t i = 0; i < text.size();) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    bool skipped = false;
    for (const char* token : kIgnored) {
      std::string t(token);
      if (text.compare(i, t.size(), t) == 0) {
        i += t.size();
        skipped = true;
        break;
      }
    }
    if (skipped) {
      continue;
    }
    size_t step = std::max<size_t>(1, Utf8CharLength(c));
    if (i + step > text.size()) {
      step = text.size() - i;
    }
    out.append(text, i, step);
    i += step;
  }
  return out;
}

int EffectiveMaxTokens(const AiConfig& cfg, int wanted_count) {
  int max_tokens = cfg.max_tokens;
  if (wanted_count > 1) {
    max_tokens = std::max(max_tokens, 40 * wanted_count + 20);
  }
  return std::min(max_tokens, 4096);
}

bool IsValidInput(const std::string& input, const AiConfig& cfg) {
  int length = static_cast<int>(input.size());
  if (length < cfg.min_input_length || length > cfg.max_input_length) {
    return false;
  }
  for (unsigned char c : input) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\'';
    if (!ok) {
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Model request
// ---------------------------------------------------------------------------

struct ModelResult {
  bool ok = false;
  std::string text;
  std::string error;
};

namespace {

const std::unordered_set<std::string>& PinyinSyllables() {
  static const std::unordered_set<std::string> kSyllables = [] {
    static const char* kList =
        "a ai an ang ao ba bai ban bang bao bei ben beng bi bian biao bie "
        "bin bing bo bu ca cai can cang cao ce cen ceng cha chai chan chang "
        "chao che chen cheng chi chong chou chu chua chuai chuan chuang chui "
        "chun chuo ci cong cou cu cuan cui cun cuo da dai dan dang dao de dei "
        "den deng di dia dian diao die ding diu dong dou du duan dui dun duo e "
        "ei en eng er fa fan fang fei fen feng fo fou fu ga gai gan gang gao "
        "ge gei gen geng gong gou gu gua guai guan guang gui gun guo ha hai "
        "han hang hao he hei hen heng hong hou hu hua huai huan huang hui hun "
        "huo ji jia jian jiang jiao jie jin jing jiong jiu ju juan jue jun ka "
        "kai kan kang kao ke kei ken keng kong kou ku kua kuai kuan kuang kui "
        "kun kuo la lai lan lang lao le lei leng li lia lian liang liao lie "
        "lin ling liu lo long lou lu luan lun luo lv lve ma mai man mang mao "
        "me mei men meng mi mian miao mie min ming miu mo mou mu na nai nan "
        "nang nao ne nei nen neng ni nian niang niao nie nin ning niu nong "
        "nou nu nuan nuo nv nve o ou pa pai pan pang pao pei pen peng pi pian "
        "piao pie pin ping po pou pu qi qia qian qiang qiao qie qin qing "
        "qiong qiu qu quan que qun ran rang rao re ren reng ri rong rou ru "
        "rua ruan rui run ruo sa sai san sang sao se sen seng sha shai shan "
        "shang shao she shei shen sheng shi shou shu shua shuai shuan shuang "
        "shui shun shuo si song sou su suan sui sun suo ta tai tan tang tao "
        "te teng ti tian tiao tie ting tong tou tu tuan tui tun tuo wa wai "
        "wan wang wei wen weng wo wu xi xia xian xiang xiao xie xin xing "
        "xiong xiu xu xuan xue xun ya yan yang yao ye yi yin ying yo yong "
        "you yu yuan yue yun za zai zan zang zao ze zei zen zeng zha zhai "
        "zhan zhang zhao zhe zhei zhen zheng zhi zhong zhou zhu zhua zhuai "
        "zhuan zhuang zhui zhun zhuo zi zong zou zu zuan zui zun zuo";
    std::unordered_set<std::string> set;
    std::istringstream stream(kList);
    std::string syllable;
    while (stream >> syllable) set.insert(syllable);
    return set;
  }();
  return kSyllables;
}

bool SegmentRun(const std::string& run, std::vector<std::string>* out) {
  const int n = static_cast<int>(run.size());
  if (n == 0) return false;
  std::vector<int> choice(n + 1, 0);
  std::vector<int> memo(n + 1, -1);  // -1 unknown, 0 fail, 1 ok
  memo[n] = 1;
  std::function<bool(int)> solve = [&](int pos) -> bool {
    if (memo[pos] != -1) return memo[pos] == 1;
    for (int len = std::min(6, n - pos); len >= 1; --len) {
      if (!PinyinSyllables().count(run.substr(pos, len))) continue;
      if (solve(pos + len)) {
        choice[pos] = len;
        memo[pos] = 1;
        return true;
      }
    }
    memo[pos] = 0;
    return false;
  };
  if (!solve(0)) return false;
  for (int pos = 0; pos < n;) {
    int len = choice[pos];
    out->push_back(run.substr(pos, len));
    pos += len;
  }
  return true;
}

// Splits full pinyin into syllables separated by spaces (e.g.
// "nilaizijikankan" -> "ni lai zi ji kan kan"). Returns "" when the input
// contains a typo/abbreviation that cannot be fully segmented, so the model
// still receives the original raw pinyin.
std::string SyllabifyPinyin(const std::string& input) {
  std::vector<std::string> words;
  std::string group;
  auto flush = [&]() -> bool {
    if (group.empty()) return false;
    std::string lower;
    lower.reserve(group.size());
    for (unsigned char c : group) lower.push_back(std::tolower(c));
    return SegmentRun(lower, &words);
  };
  for (char c : input) {
    if (c == '\'') {
      if (!flush()) return std::string();
      group.clear();
    } else {
      group.push_back(c);
    }
  }
  if (!flush()) return std::string();
  std::string joined;
  for (const std::string& word : words) {
    if (!joined.empty()) joined += " ";
    joined += word;
  }
  return joined;
}

}  // namespace

std::string BuildUserContent(const std::string& input,
                             const std::string& context) {
  const std::string spaced = SyllabifyPinyin(input);
  std::string body;
  if (!spaced.empty() && spaced != input) {
    // Keep the raw pinyin as well as an explicit syllable split. The model
    // uses the split to avoid dropping/merging syllables such as zi ji=自己.
    body = "拼音：" + input + "\n音节：" + spaced;
  } else {
    body = "拼音：" + input;
  }
  if (context.empty()) {
    return body;
  }
  return "上文：" + context + "\n" + body;
}

bool IsDeepSeekEndpoint(const AiConfig& cfg) {
  return cfg.api_url.find("deepseek") != std::string::npos ||
         cfg.model.rfind("deepseek", 0) == 0;
}

std::string EffectiveThinking(const AiConfig& cfg) {
  if (!cfg.thinking.empty()) {
    return cfg.thinking;
  }
  // DeepSeek V4.1 enables thinking by default; an input method needs the
  // final candidate text quickly, so turn it off unless explicitly requested.
  return (!cfg.IsAnthropic() && IsDeepSeekEndpoint(cfg)) ? "disabled"
                                                          : std::string();
}

std::string EffectiveModel(const AiConfig& cfg, const std::string& thinking) {
  if (thinking == "disabled" && cfg.model == "deepseek-reasoner") {
    return "deepseek-chat";
  }
  return cfg.model;
}

std::string BuildRequestBody(const AiConfig& cfg,
                             const std::string& input,
                             const std::string& context,
                             const std::string& memory_prompt) {
  const std::string user_content = BuildUserContent(input, context);
  const int wanted_count = EffectiveResultCount(cfg, input);
  const std::string system_prompt =
      SystemPromptFor(cfg, wanted_count) + memory_prompt;
  const int max_tokens = EffectiveMaxTokens(cfg, wanted_count);
  std::string body;
  if (cfg.IsAnthropic()) {
    body = "{\"model\":\"" + JsonEscape(cfg.model) + "\",\"max_tokens\":" +
           std::to_string(max_tokens);
    if (cfg.temperature >= 0) {
      body += ",\"temperature\":" + std::to_string(cfg.temperature);
    }
    body += ",\"system\":\"" + JsonEscape(system_prompt) +
            "\",\"messages\":[{\"role\":\"user\",\"content\":\"" +
            JsonEscape(user_content) + "\"}]}";
  } else {
    const std::string thinking = EffectiveThinking(cfg);
    const std::string model = EffectiveModel(cfg, thinking);
    body = "{\"model\":\"" + JsonEscape(model) +
           "\",\"stream\":false,\"max_tokens\":" +
           std::to_string(max_tokens);
    if (thinking == "disabled" || thinking == "enabled") {
      body += ",\"thinking\":{\"type\":\"" + thinking + "\"}";
      if (thinking == "enabled" && !cfg.reasoning_effort.empty()) {
        body += ",\"reasoning_effort\":\"" +
                JsonEscape(cfg.reasoning_effort) + "\"";
      }
    }
    if (cfg.temperature >= 0) {
      body += ",\"temperature\":" + std::to_string(cfg.temperature);
    }
    body += ",\"messages\":[{\"role\":\"system\",\"content\":\"" +
            JsonEscape(system_prompt) +
            "\"},{\"role\":\"user\",\"content\":\"" +
            JsonEscape(user_content) + "\"}]}";
  }
  return body;
}

std::string ExtractAnthropicText(const JsonValue& root) {
  std::string text;
  const JsonValue* content = root.Find("content");
  if (!content || !content->IsArray()) {
    return text;
  }
  for (const JsonValue& item : content->array_value) {
    if (!item.IsObject()) {
      continue;
    }
    if (item.GetString("type") == "text") {
      text += item.GetString("text");
    }
  }
  return text;
}

std::string ExtractOpenAiText(const JsonValue& root) {
  const JsonValue* choices = root.Find("choices");
  if (!choices || !choices->IsArray() || choices->array_value.empty()) {
    return std::string();
  }
  const JsonValue& first = choices->array_value.front();
  if (!first.IsObject()) {
    return std::string();
  }
  const JsonValue* content = first.FindPath("message/content");
  if (content) {
    if (content->IsString()) {
      return content->string_value;
    }
    if (content->IsArray()) {
      std::string text;
      for (const JsonValue& part : content->array_value) {
        if (part.IsObject() && part.GetString("type") == "text") {
          text += part.GetString("text");
        }
      }
      return text;
    }
  }
  const JsonValue* legacy_text = first.Find("text");
  if (legacy_text && legacy_text->IsString()) {
    return legacy_text->string_value;
  }
  return std::string();
}

ModelResult CallModel(const AiConfig& cfg,
                      const std::string& input,
                      const std::string& context,
                      const std::string& memory_prompt,
                      const std::atomic<bool>& cancel) {
  ModelResult result;
  std::vector<std::string> headers;
  headers.push_back("Content-Type: application/json");
  if (cfg.IsAnthropic()) {
    headers.push_back("x-api-key: " + cfg.api_key);
    headers.push_back("anthropic-version: 2023-06-01");
  } else {
    headers.push_back("Authorization: Bearer " + cfg.api_key);
  }

  const std::string body = BuildRequestBody(cfg, input, context, memory_prompt);
  HttpResponse response =
      HttpPostJson(cfg.api_url, headers, body, cfg.timeout_ms,
                   cfg.connect_timeout_ms, &cancel);
  if (!response.ok) {
    result.error = response.error.empty() ? "request failed" : response.error;
    if (!response.body.empty()) {
      result.error += " | " + Snippet(response.body, 200);
    }
    return result;
  }

  JsonValue root;
  std::string parse_error;
  if (!ParseJson(response.body, &root, &parse_error)) {
    result.error = "invalid JSON response: " + parse_error;
    return result;
  }

  result.text = cfg.IsAnthropic() ? ExtractAnthropicText(root)
                                  : ExtractOpenAiText(root);
  if (result.text.empty()) {
    bool reasoning_only = false;
    if (!cfg.IsAnthropic()) {
      const JsonValue* choices = root.Find("choices");
      if (choices && choices->IsArray() && !choices->array_value.empty()) {
        const JsonValue* reasoning = choices->array_value.front().FindPath(
            "message/reasoning_content");
        if (reasoning && reasoning->IsString() &&
            !reasoning->string_value.empty()) {
          reasoning_only = true;
        }
      }
    }
    result.error =
        reasoning_only
            ? "no text in response (reasoning only; set thinking: disabled or "
              "raise max_tokens)"
            : "no text in response";
    return result;
  }
  result.ok = true;
  return result;
}

std::string BuildReflectionBody(const AiConfig& cfg,
                                const std::string& system_prompt,
                                const std::string& user_prompt,
                                int max_tokens) {
  std::string body;
  if (cfg.IsAnthropic()) {
    body = "{\"model\":\"" + JsonEscape(cfg.model) + "\",\"max_tokens\":" +
           std::to_string(max_tokens);
    if (cfg.temperature >= 0) {
      body += ",\"temperature\":" + std::to_string(cfg.temperature);
    }
    body += ",\"system\":\"" + JsonEscape(system_prompt) +
            "\",\"messages\":[{\"role\":\"user\",\"content\":\"" +
            JsonEscape(user_prompt) + "\"}]}";
    return body;
  }
  const std::string thinking = EffectiveThinking(cfg);
  const std::string model = EffectiveModel(cfg, thinking);
  body = "{\"model\":\"" + JsonEscape(model) +
         "\",\"stream\":false,\"max_tokens\":" +
         std::to_string(max_tokens);
  if (thinking == "disabled" || thinking == "enabled") {
    body += ",\"thinking\":{\"type\":\"" + thinking + "\"}";
    if (thinking == "enabled" && !cfg.reasoning_effort.empty()) {
      body += ",\"reasoning_effort\":\"" + JsonEscape(cfg.reasoning_effort) +
              "\"";
    }
  }
  if (cfg.temperature >= 0) {
    body += ",\"temperature\":" + std::to_string(cfg.temperature);
  }
  body += ",\"messages\":[{\"role\":\"system\",\"content\":\"" +
          JsonEscape(system_prompt) +
          "\"},{\"role\":\"user\",\"content\":\"" +
          JsonEscape(user_prompt) + "\"}]}";
  return body;
}

ModelResult CallReflectionModel(const AiConfig& cfg,
                                const std::string& system_prompt,
                                const std::string& user_prompt) {
  ModelResult result;
  std::vector<std::string> headers;
  headers.push_back("Content-Type: application/json");
  if (cfg.IsAnthropic()) {
    headers.push_back("x-api-key: " + cfg.api_key);
    headers.push_back("anthropic-version: 2023-06-01");
  } else {
    headers.push_back("Authorization: Bearer " + cfg.api_key);
  }
  const int max_tokens = std::max(cfg.max_tokens, 768);
  const std::string body =
      BuildReflectionBody(cfg, system_prompt, user_prompt, max_tokens);
  std::atomic<bool> cancel{false};
  HttpResponse response =
      HttpPostJson(cfg.api_url, headers, body, cfg.timeout_ms,
                   cfg.connect_timeout_ms, &cancel);
  if (!response.ok) {
    result.error = response.error.empty() ? "request failed" : response.error;
    if (!response.body.empty()) {
      result.error += " | " + Snippet(response.body, 200);
    }
    return result;
  }
  JsonValue root;
  std::string parse_error;
  if (!ParseJson(response.body, &root, &parse_error)) {
    result.error = "invalid JSON response: " + parse_error;
    return result;
  }
  result.text = cfg.IsAnthropic() ? ExtractAnthropicText(root)
                                  : ExtractOpenAiText(root);
  if (result.text.empty()) {
    result.error = "no text in reflection response";
    return result;
  }
  result.ok = true;
  return result;
}

std::atomic<bool> g_ai_profile_busy{false};

void StartAiProfileReflection(const std::string& user_dir,
                              const AiConfig& cfg) {
  if (!cfg.ai_profile) {
    return;
  }
  bool expected = false;
  if (!g_ai_profile_busy.compare_exchange_strong(expected, true)) {
    return;
  }
  AiReflectionJob job = PrepareAiReflection(
      user_dir, cfg.ai_profile_min_commits,
      cfg.ai_profile_interval_minutes * 60, 40);
  if (!job.needed) {
    g_ai_profile_busy.store(false);
    return;
  }
  try {
    std::thread([user_dir, cfg, job]() {
      FileLogger logger(user_dir, cfg.debug);
      logger.Debug("AI profile reflection start");
      ModelResult result =
          CallReflectionModel(cfg, job.system_prompt, job.user_prompt);
      if (!result.ok) {
        logger.Error("AI profile reflection failed: " + result.error);
      } else {
        std::string error;
        if (ApplyAiReflection(user_dir, result.text, &error)) {
          logger.Debug("AI profile reflection updated");
        } else {
          logger.Error("AI profile reflection invalid: " + error);
        }
      }
      g_ai_profile_busy.store(false);
    }).detach();
  } catch (...) {
    g_ai_profile_busy.store(false);
  }
}

// ---------------------------------------------------------------------------
// Per-translator session: debounce, worker thread, cache, UI refresh
// ---------------------------------------------------------------------------

std::string BuildRecentContext(rime::Context* ctx, int max_chars) {
  if (!ctx || max_chars <= 0) {
    return std::string();
  }
  std::string result;
  const rime::CommitHistory& history = ctx->commit_history();
  for (auto it = history.rbegin(); it != history.rend(); ++it) {
    if (it->type == "thru" || it->text.empty()) {
      continue;
    }
    result = it->text + result;
    if (Utf8Length(result) >= max_chars) {
      break;
    }
  }
  return Utf8Tail(result, max_chars);
}

class Session : public std::enable_shared_from_this<Session> {
 public:
  Session(rime::Engine* engine, std::string user_dir)
      : engine_(engine),
        user_dir_(std::move(user_dir)),
        config_path_(user_dir_ + "/ai_candidate.yaml"),
        logger_(user_dir_, false) {
    cfg_ = LoadConfigFromUserDir(user_dir_);
    logger_.SetDebug(cfg_.debug);
    if (!cfg_.error.empty()) {
      logger_.Error("config unavailable: " + cfg_.error);
    } else {
      logger_.Debug("config loaded: provider=" + cfg_.provider +
                    " model=" + cfg_.model + " url=" + cfg_.api_url);
    }
    config_mtime_ = FileMtimeNs(config_path_);
    if (engine_) {
      if (rime::Context* ctx = engine_->context()) {
        commit_conn_ = ctx->commit_notifier().connect(
            [this](rime::Context* c) { OnCommit(c); });
      }
    }
  }

  ~Session() { Shutdown(); }

  void Start() {
    worker_ = std::thread([this] { WorkerLoop(); });
  }

  void Shutdown() {
    if (commit_conn_.connected()) {
      commit_conn_.disconnect();
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (shutdown_) {
        return;
      }
      shutdown_ = true;
      stop_ = true;
      alive_ = false;
      engine_ = nullptr;
      cancel_current_.store(true, std::memory_order_relaxed);
    }
    cv_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  // Called on the main thread from Translator::Query().
  bool Query(const std::string& input,
             rime::Context* ctx,
             std::vector<std::string>* texts,
             std::string* comment,
             double* quality);

 private:
  struct CacheEntry {
    std::vector<std::string> texts;
  };

  void MaybeReloadConfig();
  double EffectiveQualityLocked() const {
    double magnitude = std::fabs(cfg_.quality);
    return cfg_.position == "last" ? -magnitude : magnitude;
  }
  void PutCacheLocked(const std::string& key,
                      const std::vector<std::string>& texts) {
    if (cache_.find(key) == cache_.end()) {
      cache_order_.push_back(key);
    }
    cache_[key] = CacheEntry{texts};
    while (cache_order_.size() > kMaxCacheEntries) {
      const std::string oldest = cache_order_.front();
      cache_order_.pop_front();
      cache_.erase(oldest);
    }
  }
  void RememberFailureLocked(const std::string& key) {
    if (failed_until_.size() > 128) {
      failed_until_.clear();
    }
    failed_until_[key] = Clock::now() + std::chrono::milliseconds(2000);
  }
  void WorkerLoop();
  void ScheduleUiRefresh();
  void OnMainRefresh();
  void OnCommit(rime::Context* ctx);

  static constexpr size_t kMaxCacheEntries = 64;

  rime::Engine* engine_ = nullptr;
  std::string user_dir_;
  std::string config_path_;
  boost::signals2::connection commit_conn_;
  FileLogger logger_;

  mutable std::mutex mu_;
  std::condition_variable cv_;
  bool stop_ = false;
  bool shutdown_ = false;
  bool alive_ = true;
  AiConfig cfg_;
  int64_t config_mtime_ = 0;

  std::thread worker_;
  uint64_t generation_ = 0;
  uint64_t processed_generation_ = 0;
  std::string pending_key_;
  std::string pending_input_;
  std::string pending_context_;
  Clock::time_point pending_due_;
  std::atomic<bool> cancel_current_{false};

  std::string last_query_key_;
  std::string last_query_input_;
  std::string visible_key_;
  std::vector<std::string> visible_texts_;
  bool has_visible_ = false;

  std::unordered_map<std::string, CacheEntry> cache_;
  std::deque<std::string> cache_order_;
  std::unordered_map<std::string, Clock::time_point> failed_until_;
};

void Session::MaybeReloadConfig() {
  const int64_t mtime = FileMtimeNs(config_path_);
  if (mtime == config_mtime_) {
    return;
  }
  config_mtime_ = mtime;
  AiConfig fresh = LoadConfigFromUserDir(user_dir_);
  std::lock_guard<std::mutex> lock(mu_);
  cfg_ = std::move(fresh);
  logger_.SetDebug(cfg_.debug);
  cache_.clear();
  cache_order_.clear();
  failed_until_.clear();
  has_visible_ = false;
  visible_key_.clear();
  visible_texts_.clear();
  pending_key_.clear();
  ++generation_;
  cancel_current_.store(true, std::memory_order_relaxed);
  cv_.notify_all();
  if (!cfg_.error.empty()) {
    logger_.Error("config unavailable: " + cfg_.error);
  } else {
    logger_.Debug("config reloaded: provider=" + cfg_.provider +
                  " model=" + cfg_.model + " url=" + cfg_.api_url);
  }
}

bool Session::Query(const std::string& input,
                    rime::Context* ctx,
                    std::vector<std::string>* texts,
                    std::string* comment,
                    double* quality) {
  MaybeReloadConfig();

  int context_chars = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    context_chars = cfg_.context_chars;
  }
  const std::string context = BuildRecentContext(ctx, context_chars);
  const std::string key = context + '\x1f' + input;
  const Clock::time_point now = Clock::now();

  std::lock_guard<std::mutex> lock(mu_);
  last_query_key_ = key;
  last_query_input_ = input;

  if (!cfg_.enabled || !IsValidInput(input, cfg_)) {
    if (!pending_key_.empty()) {
      pending_key_.clear();
      ++generation_;
      cancel_current_.store(true, std::memory_order_relaxed);
      cv_.notify_all();
    }
    return false;
  }

  auto cached = cache_.find(key);
  if (cached != cache_.end()) {
    *texts = cached->second.texts;
    *comment = cfg_.comment;
    *quality = EffectiveQualityLocked();
    return true;
  }
  if (has_visible_ && visible_key_ == key) {
    *texts = visible_texts_;
    *comment = cfg_.comment;
    *quality = EffectiveQualityLocked();
    return true;
  }

  auto failed = failed_until_.find(key);
  if (failed != failed_until_.end()) {
    if (now < failed->second) {
      return false;
    }
    failed_until_.erase(failed);
  }

  if (pending_key_ != key) {
    pending_key_ = key;
    pending_input_ = input;
    pending_context_ = context;
    pending_due_ = now + std::chrono::milliseconds(cfg_.debounce_ms);
    ++generation_;
    cancel_current_.store(true, std::memory_order_relaxed);
    cv_.notify_all();
  }
  return false;
}

void Session::WorkerLoop() {
  for (;;) {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait(lock, [this] {
      return stop_ || generation_ != processed_generation_;
    });
    if (stop_) {
      break;
    }

    const uint64_t my_generation = generation_;
    const Clock::time_point due = pending_due_;
    const bool changed = cv_.wait_until(lock, due, [this, my_generation] {
      return stop_ || generation_ != my_generation;
    });
    if (stop_) {
      break;
    }
    if (changed) {
      continue;  // a newer keystroke moved the deadline
    }
    processed_generation_ = my_generation;
    if (pending_key_.empty() || pending_input_.empty()) {
      continue;
    }

    const std::string key = pending_key_;
    const std::string input = pending_input_;
    const std::string context = pending_context_;
    const AiConfig cfg = cfg_;
    // Reset the cancel flag while still holding the mutex so a keystroke that
    // arrives right after unlock cannot be overwritten.
    cancel_current_.store(false, std::memory_order_relaxed);
    lock.unlock();

    logger_.Debug("request start input=" + input +
                  (context.empty() ? "" : " context=" + context) +
                  " model=" + cfg.model);
    const std::string memory_prompt = MemoryPromptForRequest(user_dir_, input);
    if (!memory_prompt.empty()) {
      logger_.Debug("memory prompt applied (" +
                    std::to_string(memory_prompt.size()) + " bytes)");
    }
    const Clock::time_point started = Clock::now();
    const ModelResult model =
        CallModel(cfg, input, context, memory_prompt, cancel_current_);
    const long long elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() -
                                                              started)
            .count();

    bool should_refresh = false;
    {
      std::lock_guard<std::mutex> guard(mu_);
      if (stop_) {
        break;
      }
      if (!model.ok) {
        if (model.error == "cancelled") {
          logger_.Debug("request cancelled after " +
                        std::to_string(elapsed_ms) + "ms");
        } else {
          RememberFailureLocked(key);
          logger_.Error("request failed after " +
                        std::to_string(elapsed_ms) + "ms: " + model.error);
        }
        continue;
      }
      std::vector<std::string> candidates = SplitCandidates(
          model.text, EffectiveResultCount(cfg, input), cfg.max_output_chars);
      if (candidates.empty()) {
        RememberFailureLocked(key);
        logger_.Error("empty output after cleaning");
        continue;
      }
      std::string joined;
      for (const std::string& candidate : candidates) {
        if (!joined.empty()) {
          joined += " | ";
        }
        joined += candidate;
      }
      logger_.Debug("request ok in " + std::to_string(elapsed_ms) + "ms: " +
                    joined);
      PutCacheLocked(key, candidates);
      if (key == last_query_key_) {
        visible_key_ = key;
        visible_texts_ = candidates;
        has_visible_ = true;
        should_refresh = true;
      }
    }
    if (should_refresh) {
      ScheduleUiRefresh();
    }
  }
}

void Session::ScheduleUiRefresh() {
  std::shared_ptr<Session> self = shared_from_this();
#ifdef __APPLE__
  dispatch_async(dispatch_get_main_queue(), ^{
    self->OnMainRefresh();
  });
#else
  self->OnMainRefresh();
#endif
}

void Session::OnMainRefresh() {
  rime::Engine* engine = nullptr;
  std::string expected_input;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!alive_ || !engine_) {
      return;
    }
    if (!has_visible_ || visible_key_ != last_query_key_) {
      return;
    }
    engine = engine_;
    expected_input = last_query_input_;
  }

  rime::Context* ctx = engine->context();
  if (!ctx) {
    return;
  }
  if (ctx->input() != expected_input) {
    return;
  }

  // Re-run the engine's translator stage so our Query() sees the cached AI
  // result and yields it into the candidate menu.
  if (!ctx->RefreshNonConfirmedComposition()) {
    return;
  }
  // Reserved property understood by newer Squirrel: re-pull the context and
  // redraw the candidate panel without clearing reserved comment styling.
  ctx->set_property("_refresh_ui", "1");

  // Squirrel 1.1.2 (and older) does not know `_refresh_ui`. In that host the
  // composition already holds the AI candidate, so nudge the input controller
  // into its own rimeUpdate() without inserting any text.
  if (!SquirrelSupportsReservedRefresh()) {
    const bool refreshed = RequestLegacySquirrelRefresh();
    logger_.Debug(refreshed ? "legacy Squirrel UI refresh requested"
                            : "legacy Squirrel UI refresh unavailable");
  }
}

void Session::OnCommit(rime::Context* ctx) {
  if (!ctx) {
    return;
  }
  const std::string text = ctx->GetCommitText();
  if (text.empty()) {
    return;
  }
  std::string input;
  AiConfig snapshot;
  {
    std::lock_guard<std::mutex> lock(mu_);
    input = last_query_input_;
    last_query_input_.clear();
    snapshot = cfg_;
  }
  if (snapshot.auto_learn) {
    MemoryRecordCommit(user_dir_, input, text);
    StartAiProfileReflection(user_dir_, snapshot);
  }
}

// ---------------------------------------------------------------------------
// Rime translator component
// ---------------------------------------------------------------------------

class AiCandidateTranslator : public rime::Translator {
 public:
  explicit AiCandidateTranslator(const rime::Ticket& ticket)
      : rime::Translator(ticket) {
    session_ = std::make_shared<Session>(engine_, ResolveUserDataDir());
    session_->Start();
  }

  ~AiCandidateTranslator() override {
    if (session_) {
      session_->Shutdown();
    }
  }

  rime::an<rime::Translation> Query(const std::string& input,
                                    const rime::Segment& segment) override {
    if (!session_ || !engine_) {
      return nullptr;
    }
    rime::Context* ctx = engine_->context();
    if (!ctx) {
      return nullptr;
    }
    // Only translate when the segment covers the entire composition, so the
    // suggestion is always for the complete pinyin string.
    if (segment.start != 0 || ctx->input() != input) {
      return nullptr;
    }
    if (ctx->get_option("ascii_mode")) {
      return nullptr;
    }

    std::vector<std::string> texts;
    std::string comment;
    double quality = 0.0;
    if (!session_->Query(input, ctx, &texts, &comment, &quality) ||
        texts.empty()) {
      return nullptr;
    }
    auto translation = rime::New<rime::FifoTranslation>();
    for (size_t i = 0; i < texts.size(); ++i) {
      auto candidate = rime::New<rime::SimpleCandidate>(
          "rime_aime", segment.start, segment.end, texts[i], comment);
      candidate->set_quality(quality - 0.001 * static_cast<double>(i));
      translation->Append(candidate);
    }
    if (translation->exhausted()) {
      return nullptr;
    }
    return translation;
  }

 private:
  std::shared_ptr<Session> session_;
};

}  // namespace

}  // namespace aic

static void rime_aime_initialize() {
  aic::InstallSquirrelUiBridge();
  rime::Registry::instance().Register(
      "rime_aime_translator",
      new rime::Component<aic::AiCandidateTranslator>());
}

static void rime_aime_finalize() {}

RIME_REGISTER_MODULE(aime)
