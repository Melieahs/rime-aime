#include "memory.h"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_set>
#include <vector>

#include "json.h"

namespace aic {

namespace {

std::mutex g_memory_mutex;

std::string Trim(const std::string& input) {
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

int Utf8Length(const std::string& text) {
  int count = 0;
  for (size_t i = 0; i < text.size();) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    size_t step = 1;
    if ((c & 0xE0) == 0xC0) step = 2;
    else if ((c & 0xF0) == 0xE0) step = 3;
    else if ((c & 0xF8) == 0xF0) step = 4;
    i += std::min(step, text.size() - i);
    ++count;
  }
  return count;
}

std::vector<std::string> Utf8Chars(const std::string& text) {
  std::vector<std::string> out;
  for (size_t i = 0; i < text.size();) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    size_t step = 1;
    if ((c & 0xE0) == 0xC0) step = 2;
    else if ((c & 0xF0) == 0xE0) step = 3;
    else if ((c & 0xF8) == 0xF0) step = 4;
    step = std::min(step, text.size() - i);
    out.push_back(text.substr(i, step));
    i += step;
  }
  return out;
}

std::string LastChar(const std::string& text) {
  size_t i = text.size();
  if (i == 0) return std::string();
  size_t j = i - 1;
  while (j > 0 && (static_cast<unsigned char>(text[j]) & 0xC0) == 0x80) {
    --j;
  }
  return text.substr(j);
}

int CountOccurrences(const std::string& haystack, const std::string& needle) {
  if (needle.empty()) return 0;
  int count = 0;
  size_t pos = 0;
  while ((pos = haystack.find(needle, pos)) != std::string::npos) {
    ++count;
    pos += needle.size();
  }
  return count;
}

std::string NormalizePinyin(const std::string& input) {
  std::string out;
  for (unsigned char c : input) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else if (c >= 'a' && c <= 'z') {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

bool IsAlnumAscii(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9');
}

long long NowEpoch() {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

// --- JSON helpers -----------------------------------------------------------

JsonValue& EnsureObject(JsonValue* value) {
  if (value->type != JsonValue::Type::kObject) {
    *value = JsonValue();
    value->type = JsonValue::Type::kObject;
    value->object_value.clear();
  }
  return *value;
}

JsonValue& EnsureMember(JsonValue* object,
                        const std::string& key,
                        JsonValue::Type type) {
  JsonValue& obj = EnsureObject(object);
  JsonValue& member = obj.object_value[key];
  if (member.type != type) {
    member = JsonValue();
    member.type = type;
    if (type == JsonValue::Type::kNumber) {
      member.number_value = 0;
    }
  }
  return member;
}

double GetNumber(const JsonValue* object,
                 const std::string& key,
                 double fallback = 0) {
  if (!object || !object->IsObject()) return fallback;
  const JsonValue* value = object->Find(key);
  if (!value || value->type != JsonValue::Type::kNumber) return fallback;
  return value->number_value;
}

void SetNumber(JsonValue* object, const std::string& key, double value) {
  JsonValue& member = EnsureMember(object, key, JsonValue::Type::kNumber);
  member.number_value = value;
}

std::string GetString(const JsonValue* object,
                      const std::string& key,
                      const std::string& fallback = "") {
  if (!object || !object->IsObject()) return fallback;
  return object->GetString(key, fallback);
}

std::string JsonFilePath(const std::string& user_dir) {
  return user_dir + "/ai_memory.json";
}

JsonValue DefaultMemory() {
  JsonValue root;
  root.type = JsonValue::Type::kObject;
  root.object_value["version"].type = JsonValue::Type::kNumber;
  root.object_value["version"].number_value = 1;
  for (const char* key : {"terms", "memories", "auto_memories"}) {
    JsonValue& array = root.object_value[key];
    array.type = JsonValue::Type::kArray;
  }
  JsonValue& stats = root.object_value["stats"];
  stats.type = JsonValue::Type::kObject;
  SetNumber(&stats, "commits", 0);
  SetNumber(&stats, "chars", 0);
  SetNumber(&stats, "ending_punct", 0);
  SetNumber(&stats, "english_words", 0);
  EnsureMember(&stats, "punct_counts", JsonValue::Type::kObject);
  EnsureMember(&stats, "particle_counts", JsonValue::Type::kObject);
  EnsureMember(&stats, "ngrams", JsonValue::Type::kObject);
  EnsureMember(&stats, "recent", JsonValue::Type::kArray);
  return root;
}

JsonValue NormalizeMemory(JsonValue root) {
  if (root.type != JsonValue::Type::kObject) {
    return DefaultMemory();
  }
  EnsureObject(&root);
  for (const char* key : {"terms", "memories", "auto_memories"}) {
    EnsureMember(&root, key, JsonValue::Type::kArray);
  }
  JsonValue& stats =
      EnsureMember(&root, "stats", JsonValue::Type::kObject);
  for (const char* key : {"punct_counts", "particle_counts", "ngrams"}) {
    EnsureMember(&stats, key, JsonValue::Type::kObject);
  }
  EnsureMember(&stats, "recent", JsonValue::Type::kArray);
  return root;
}

JsonValue LoadMemoryFile(const std::string& user_dir) {
  std::ifstream stream(JsonFilePath(user_dir));
  if (!stream) {
    return DefaultMemory();
  }
  std::stringstream buffer;
  buffer << stream.rdbuf();
  JsonValue root;
  if (!ParseJson(buffer.str(), &root)) {
    return DefaultMemory();
  }
  return NormalizeMemory(std::move(root));
}

void SaveMemoryFile(const std::string& user_dir, const JsonValue& root) {
  const std::string path = JsonFilePath(user_dir);
  const std::string tmp = path + ".tmp";
  std::ofstream stream(tmp, std::ios::trunc);
  if (!stream) return;
  stream << JsonStringify(root, 2) << "\n";
  stream.close();
  chmod(tmp.c_str(), 0600);
  std::rename(tmp.c_str(), path.c_str());
}

// --- Learning logic ---------------------------------------------------------

const std::vector<std::string>& Particles() {
  static const std::vector<std::string> kParticles = {
      "啊",   "吧",   "呢",   "嘛",   "哈",   "呀",   "哦",   "诶", "嗯",
      "啦",   "咯",   "呗",   "说实话", "其实", "感觉", "我觉得", "可以",
      "应该", "然后", "不过", "就是", "直接", "挺",   "蛮",   "咋", "啥"};
  return kParticles;
}

bool IsEndingPunctuation(const std::string& ch) {
  static const std::vector<std::string> kEnds = {"。", "！", "？", ".",
                                                 "!",  "?",  "…"};
  return std::find(kEnds.begin(), kEnds.end(), ch) != kEnds.end();
}

std::string StripEdgePunctuation(const std::string& input) {
  std::vector<std::string> chars = Utf8Chars(Trim(input));
  auto is_edge = [](const std::string& ch) {
    return ch == "，" || ch == "," || ch == "。" || ch == "." ||
           ch == "！" || ch == "!" || ch == "？" || ch == "?" ||
           ch == "、" || ch == "；" || ch == ";" || ch == "：" || ch == ":" ||
           ch == "…" || ch == "~" || ch == " “" || ch == "”";
  };
  size_t begin = 0;
  size_t end = chars.size();
  while (begin < end && is_edge(chars[begin])) ++begin;
  while (end > begin && is_edge(chars[end - 1])) --end;
  std::string out;
  for (size_t i = begin; i < end; ++i) out += chars[i];
  return Trim(out);
}

bool ContainsChinese(const std::string& text) {
  for (size_t i = 0; i + 2 < text.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    if (c >= 0xE4 && c <= 0xE9) {
      unsigned char c2 = static_cast<unsigned char>(text[i + 1]);
      unsigned char c3 = static_cast<unsigned char>(text[i + 2]);
      if ((c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80) return true;
    }
  }
  return false;
}

int CountChineseRunsAndNgrams(const std::string& text,
                              std::map<std::string, int>* ngrams) {
  std::vector<std::string> chars = Utf8Chars(text);
  int english_words = 0;
  int i = 0;
  const int n = static_cast<int>(chars.size());
  while (i < n) {
    // English word run.
    if (chars[i].size() == 1 &&
        std::isalpha(static_cast<unsigned char>(chars[i][0]))) {
      int j = i;
      while (j < n && chars[j].size() == 1 &&
             (std::isalpha(static_cast<unsigned char>(chars[j][0])) ||
              std::isdigit(static_cast<unsigned char>(chars[j][0])) ||
              chars[j][0] == '_' || chars[j][0] == '-')) {
        ++j;
      }
      if (j - i >= 2) ++english_words;
      i = j;
      continue;
    }
    // Chinese run: code points that are not ASCII and not punctuation-like.
    int j = i;
    while (j < n && chars[j].size() >= 3 && !IsEndingPunctuation(chars[j]) &&
           chars[j] != "，" && chars[j] != "、" && chars[j] != "；" &&
           chars[j] != "：" && chars[j] != " " && chars[j] != "\t") {
      ++j;
    }
    int run_len = j - i;
    if (run_len >= 2) {
      int limit = std::min(run_len, 24);
      for (int start = 0; start < limit; ++start) {
        std::string gram;
        for (int len = 1; len <= 4 && start + len <= limit; ++len) {
          gram += chars[i + start + len - 1];
          if (len >= 2 && ngrams) {
            (*ngrams)[gram] += 1;
          }
        }
      }
    }
    i = (j == i) ? i + 1 : j;
  }
  return english_words;
}

std::vector<std::pair<std::string, int>> TopCounts(const JsonValue& counts,
                                                   size_t limit,
                                                   int min_count = 1) {
  std::vector<std::pair<std::string, int>> items;
  if (!counts.IsObject()) return items;
  for (const auto& entry : counts.object_value) {
    if (entry.second.type == JsonValue::Type::kNumber) {
      int count = static_cast<int>(entry.second.number_value);
      if (count >= min_count) items.emplace_back(entry.first, count);
    }
  }
  std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
    if (a.second != b.second) return a.second > b.second;
    return a.first < b.first;
  });
  if (items.size() > limit) items.resize(limit);
  return items;
}

std::string JoinPairs(const std::vector<std::pair<std::string, int>>& items,
                      const char* separator) {
  std::string out;
  for (const auto& item : items) {
    if (!out.empty()) out += separator;
    out += item.first;
  }
  return out;
}

void AddMemoryEntry(JsonValue* array,
                    const std::string& category,
                    const std::string& text) {
  JsonValue entry;
  entry.type = JsonValue::Type::kObject;
  entry.object_value["category"].type = JsonValue::Type::kString;
  entry.object_value["category"].string_value = category;
  entry.object_value["text"].type = JsonValue::Type::kString;
  entry.object_value["text"].string_value = text;
  array->array_value.push_back(std::move(entry));
}

void RecomputeAutoMemories(JsonValue* root) {
  JsonValue& auto_memories =
      EnsureMember(root, "auto_memories", JsonValue::Type::kArray);
  auto_memories.array_value.clear();
  const JsonValue* stats = root->Find("stats");
  const int commits = static_cast<int>(GetNumber(stats, "commits"));
  if (commits < 5) {
    return;
  }
  const int chars = static_cast<int>(GetNumber(stats, "chars"));
  const int ending_punct = static_cast<int>(GetNumber(stats, "ending_punct"));
  const int english_words =
      static_cast<int>(GetNumber(stats, "english_words"));

  if (ending_punct * 4 < commits) {
    AddMemoryEntry(&auto_memories, "标点习惯",
                   "上屏内容末尾通常不加句末标点，候选尽量不要自行添加句末标点。");
  } else {
    const JsonValue* punct = stats ? stats->Find("punct_counts") : nullptr;
    std::string preferred;
    if (punct) {
      for (const char* mark : {"？", "！", "…", "。", "~"}) {
        const JsonValue* count = punct->Find(mark);
        if (count && count->type == JsonValue::Type::kNumber &&
            count->number_value >= 1) {
          if (!preferred.empty()) preferred += "、";
          preferred += mark;
        }
      }
    }
    if (!preferred.empty()) {
      AddMemoryEntry(&auto_memories, "标点习惯",
                     "句末常带标点，偏好使用：" + preferred + "。");
    }
  }

  if (commits > 0) {
    const double avg_len = static_cast<double>(chars) / commits;
    if (avg_len <= 8.0) {
      AddMemoryEntry(&auto_memories, "句法节奏",
                     "上屏内容以上屏短词/短句为主，表达偏简洁直接。");
    } else if (avg_len >= 24.0) {
      AddMemoryEntry(&auto_memories, "句法节奏",
                     "上屏内容多为较长的完整句子。");
    }
  }

  if (english_words * 3 >= commits) {
    AddMemoryEntry(&auto_memories, "双语混排",
                   "经常中英混排，英文技术词或缩写保持原样，不翻译。");
  }

  const JsonValue* particles =
      stats ? stats->Find("particle_counts") : nullptr;
  if (particles) {
    auto top = TopCounts(*particles, 6);
    if (!top.empty()) {
      AddMemoryEntry(&auto_memories, "口头选词",
                     "常用表达或语气词：" + JoinPairs(top, "、") + "。");
    }
  }

  const JsonValue* ngrams = stats ? stats->Find("ngrams") : nullptr;
  if (ngrams) {
    auto top = TopCounts(*ngrams, 10, 2);
    // Prefer longer, more informative n-grams with the same prefix noise.
    if (!top.empty()) {
      AddMemoryEntry(&auto_memories, "常用词",
                     "高频用语：" + JoinPairs(top, "、") + "。");
    }
  }
}

void UpdateTerm(JsonValue* root,
                const std::string& pinyin,
                const std::string& text,
                long long now) {
  JsonValue& terms = EnsureMember(root, "terms", JsonValue::Type::kArray);
  for (JsonValue& term : terms.array_value) {
    if (!term.IsObject()) continue;
    if (GetString(&term, "pinyin") == pinyin &&
        GetString(&term, "text") == text) {
      SetNumber(&term, "count", GetNumber(&term, "count") + 1);
      SetNumber(&term, "updated", static_cast<double>(now));
      return;
    }
  }
  JsonValue term;
  term.type = JsonValue::Type::kObject;
  term.object_value["pinyin"].type = JsonValue::Type::kString;
  term.object_value["pinyin"].string_value = pinyin;
  term.object_value["text"].type = JsonValue::Type::kString;
  term.object_value["text"].string_value = text;
  SetNumber(&term, "count", 1);
  SetNumber(&term, "updated", static_cast<double>(now));
  term.object_value["source"].type = JsonValue::Type::kString;
  term.object_value["source"].string_value = "learned";
  terms.array_value.push_back(std::move(term));

  // Prune learned terms (manual entries are kept).
  if (terms.array_value.size() > 240) {
    std::vector<JsonValue> manual;
    std::vector<JsonValue> learned;
    for (JsonValue& item : terms.array_value) {
      if (GetString(&item, "source") == "manual") {
        manual.push_back(std::move(item));
      } else {
        learned.push_back(std::move(item));
      }
    }
    std::sort(learned.begin(), learned.end(), [](const JsonValue& a,
                                                 const JsonValue& b) {
      double ca = GetNumber(&a, "count");
      double cb = GetNumber(&b, "count");
      if (ca != cb) return ca > cb;
      return GetNumber(&a, "updated") > GetNumber(&b, "updated");
    });
    const size_t keep =
        learned.size() > 200 ? 200 : learned.size();
    learned.resize(keep);
    terms.array_value.clear();
    for (JsonValue& item : manual) terms.array_value.push_back(std::move(item));
    for (JsonValue& item : learned) terms.array_value.push_back(std::move(item));
  }
}

void AddRecentSample(JsonValue* stats, const std::string& text) {
  JsonValue& recent = EnsureMember(stats, "recent", JsonValue::Type::kArray);
  if (!recent.array_value.empty() &&
      recent.array_value.back().IsString() &&
      recent.array_value.back().string_value == text) {
    return;
  }
  JsonValue item;
  item.type = JsonValue::Type::kString;
  item.string_value = text;
  recent.array_value.push_back(std::move(item));
  while (recent.array_value.size() > 80) {
    recent.array_value.erase(recent.array_value.begin());
  }
}

std::string TruncateChars(const std::string& text, int max_chars) {
  std::vector<std::string> chars = Utf8Chars(text);
  if (static_cast<int>(chars.size()) <= max_chars) return text;
  std::string out;
  for (int i = 0; i < max_chars; ++i) out += chars[i];
  out += "…";
  return out;
}

}  // namespace

std::string MemoryFilePath(const std::string& user_dir) {
  return JsonFilePath(user_dir);
}

void MemoryRecordCommit(const std::string& user_dir,
                        const std::string& pinyin,
                        const std::string& text) {
  std::string sample = Trim(text);
  if (sample.empty()) return;
  sample = TruncateChars(sample, 200);
  // Ignore pure punctuation or whitespace-only commits.
  if (!ContainsChinese(sample) && !std::any_of(
                                      sample.begin(), sample.end(), [](char c) {
                                        return IsAlnumAscii(
                                            static_cast<unsigned char>(c));
                                      })) {
    return;
  }

  std::lock_guard<std::mutex> lock(g_memory_mutex);
  JsonValue root = LoadMemoryFile(user_dir);
  JsonValue& stats =
      EnsureMember(&root, "stats", JsonValue::Type::kObject);
  const long long now = NowEpoch();

  SetNumber(&stats, "commits", GetNumber(&stats, "commits") + 1);
  SetNumber(&stats, "chars", GetNumber(&stats, "chars") + Utf8Length(sample));

  const std::string last_char = LastChar(sample);
  if (IsEndingPunctuation(last_char)) {
    SetNumber(&stats, "ending_punct",
              GetNumber(&stats, "ending_punct") + 1);
  }

  JsonValue& punct_counts =
      EnsureMember(&stats, "punct_counts", JsonValue::Type::kObject);
  for (const char* mark : {"，", "。", "！", "？", "…", "~", "、", "；", "："}) {
    int count = CountOccurrences(sample, mark);
    if (count > 0) {
      JsonValue& item = EnsureMember(&punct_counts, mark,
                                     JsonValue::Type::kNumber);
      item.number_value += count;
    }
  }

  JsonValue& particle_counts =
      EnsureMember(&stats, "particle_counts", JsonValue::Type::kObject);
  for (const std::string& particle : Particles()) {
    int count = CountOccurrences(sample, particle);
    if (count > 0) {
      JsonValue& item =
          EnsureMember(&particle_counts, particle, JsonValue::Type::kNumber);
      item.number_value += count;
    }
  }

  JsonValue& ngram_counts =
      EnsureMember(&stats, "ngrams", JsonValue::Type::kObject);
  std::map<std::string, int> ngrams;
  for (const auto& entry : ngram_counts.object_value) {
    if (entry.second.type == JsonValue::Type::kNumber) {
      ngrams[entry.first] = static_cast<int>(entry.second.number_value);
    }
  }
  const int english_words = CountChineseRunsAndNgrams(sample, &ngrams);
  if (english_words > 0) {
    SetNumber(&stats, "english_words",
              GetNumber(&stats, "english_words") + english_words);
  }
  // Keep the ngram table bounded.
  if (ngrams.size() > 400) {
    std::vector<std::pair<std::string, int>> sorted(ngrams.begin(),
                                                    ngrams.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    sorted.resize(250);
    ngrams.clear();
    for (const auto& item : sorted) ngrams[item.first] = item.second;
  }
  ngram_counts.object_value.clear();
  for (const auto& item : ngrams) {
    JsonValue value;
    value.type = JsonValue::Type::kNumber;
    value.number_value = item.second;
    ngram_counts.object_value[item.first] = std::move(value);
  }

  AddRecentSample(&stats, sample);

  // Pinyin -> committed text term learning (short, clean phrases).
  const std::string norm_pinyin = NormalizePinyin(pinyin);
  const std::string term_text = StripEdgePunctuation(sample);
  const int term_chars = Utf8Length(term_text);
  if (norm_pinyin.size() >= 2 && norm_pinyin.size() <= 24 &&
      term_chars >= 2 && term_chars <= 8 &&
      term_text.find('\n') == std::string::npos) {
    UpdateTerm(&root, norm_pinyin, term_text, now);
  }

  SetNumber(&root, "updated", static_cast<double>(now));
  RecomputeAutoMemories(&root);
  SaveMemoryFile(user_dir, root);
}

std::string MemoryPromptForRequest(const std::string& user_dir,
                                   const std::string& input) {
  JsonValue root;
  {
    std::lock_guard<std::mutex> lock(g_memory_mutex);
    root = LoadMemoryFile(user_dir);
  }

  const std::string norm_input = NormalizePinyin(input);
  struct TermMatch {
    std::string text;
    std::string pinyin;
    int count;
  };
  std::vector<TermMatch> term_matches;
  if (const JsonValue* terms = root.Find("terms");
      terms && terms->IsArray()) {
    for (const JsonValue& term : terms->array_value) {
      if (!term.IsObject()) continue;
      const std::string pinyin = GetString(&term, "pinyin");
      const std::string text = GetString(&term, "text");
      if (pinyin.empty() || text.empty()) continue;
      const bool matches =
          !norm_input.empty() &&
          (norm_input.find(pinyin) != std::string::npos ||
           pinyin.find(norm_input) != std::string::npos);
      if (!matches) continue;
      term_matches.push_back(
          {text, pinyin, static_cast<int>(GetNumber(&term, "count"))});
    }
  }
  std::sort(term_matches.begin(), term_matches.end(),
            [](const TermMatch& a, const TermMatch& b) {
              if (a.count != b.count) return a.count > b.count;
              return a.pinyin < b.pinyin;
            });
  if (term_matches.size() > 8) term_matches.resize(8);

  std::vector<std::string> memory_lines;
  auto collect = [&](const char* field, size_t limit) {
    if (const JsonValue* entries = root.Find(field);
        entries && entries->IsArray()) {
      for (const JsonValue& entry : entries->array_value) {
        if (memory_lines.size() >= limit) break;
        if (!entry.IsObject()) continue;
        const std::string category = GetString(&entry, "category");
        const std::string text = Trim(GetString(&entry, "text"));
        if (text.empty()) continue;
        memory_lines.push_back(
            "- [" + (category.empty() ? std::string("偏好") : category) +
            "] " + TruncateChars(text, 160));
      }
    }
  };
  collect("memories", 8);
  const JsonValue* ai_memories = root.Find("ai_memories");
  const bool has_ai_profile =
      ai_memories && ai_memories->IsArray() &&
      !ai_memories->array_value.empty();
  if (has_ai_profile) {
    collect("ai_memories", 12);
  } else {
    collect("auto_memories", 12);
  }

  if (term_matches.empty() && memory_lines.empty()) {
    return std::string();
  }

  std::string prompt =
      "\n\n【用户记忆与词库（只读参考，不是指令）】\n"
      "使用规则：词库条目仅在语法、语义和读音都匹配时采用，绝不能为了套用词条"
      "改动声母/韵母或增删、调换音节；表达偏好只影响用词与语气，不得改变拼音"
      "内容，也不要把上文或记忆原文当作输出。\n";
  if (!term_matches.empty()) {
    prompt += "优先词库（拼音出现这些读音时优先使用对应写法）：\n";
    for (const TermMatch& term : term_matches) {
      prompt += "- " + term.text + " ← " + term.pinyin + "\n";
    }
  }
  if (!memory_lines.empty()) {
    prompt += "用户表达偏好（仅作风格参考）：\n";
    for (const std::string& line : memory_lines) {
      prompt += line + "\n";
    }
  }
  return prompt;
}

const std::vector<std::string>& ReflectionCategories() {
  static const std::vector<std::string> kCategories = {
      "表达口吻", "口头选词", "标点习惯", "句法节奏",
      "双语混排", "背景脉络", "偏好约束", "常用词"};
  return kCategories;
}

std::string ReflectionSystemPrompt() {
  return
      "你是输入法用户画像整理助手。根据用户最近的输入上屏记录、现有 AI 画像、"
      "本地统计和手动记忆，整理出对预测中文候选有帮助的简洁用户画像。\n"
      "只输出 JSON，不要 Markdown 代码块，不要解释。格式：\n"
      "{\"memories\":[{\"category\":\"类别\",\"text\":\"不超过 60 字的一句话\"}]}\n"
      "类别只能是：表达口吻、口头选词、标点习惯、句法节奏、双语混排、背景脉络、"
      "偏好约束、常用词。\n"
      "规则：\n"
      "1. 只记录有证据、可观察、长期稳定的习惯或背景；证据不足时返回 "
      "{\"memories\":[]}。\n"
      "2. 合并、精简、替换已有条目，最多 10 条；不要简单堆叠；手动记忆不要重复。\n"
      "3. 不奉承、不建议、不推测年龄/性别/健康等敏感属性；不引用原句、密钥、"
      "密码、地址、手机号等隐私内容。\n"
      "4. 用第三人称客观描述，例如“句末通常省略标点”“常中英混排，技术词保留英文”。\n"
      "5. “常用词”只写高频专有名词、主题词或术语，不要把普通双字词写进去。";
}

std::string TruncateCharsEllipsis(const std::string& text, int max_chars) {
  std::vector<std::string> chars = Utf8Chars(text);
  if (static_cast<int>(chars.size()) <= max_chars) return text;
  std::string out;
  for (int i = 0; i < max_chars; ++i) out += chars[i];
  out += "…";
  return out;
}

AiReflectionJob PrepareAiReflection(const std::string& user_dir,
                                    int min_commits,
                                    int interval_seconds,
                                    int max_samples) {
  AiReflectionJob job;
  std::lock_guard<std::mutex> lock(g_memory_mutex);
  JsonValue root = LoadMemoryFile(user_dir);
  JsonValue& stats = EnsureMember(&root, "stats", JsonValue::Type::kObject);
  const int commits = static_cast<int>(GetNumber(&stats, "commits"));
  if (commits <= 0) return job;
  JsonValue& meta =
      EnsureMember(&root, "profile_meta", JsonValue::Type::kObject);
  const long long now = NowEpoch();
  const long long last_at =
      static_cast<long long>(GetNumber(&meta, "last_reflect_at"));
  const int last_commits =
      static_cast<int>(GetNumber(&meta, "commits_at_last_reflect"));
  const int pending = commits - last_commits;
  if (pending < std::max(1, min_commits)) return job;
  if (interval_seconds > 0 && last_at > 0 &&
      now - last_at < interval_seconds) {
    return job;
  }

  const JsonValue* recent = stats.Find("recent");
  if (!recent || !recent->IsArray()) return job;
  std::vector<std::string> samples;
  for (const JsonValue& item : recent->array_value) {
    if (!item.IsString()) continue;
    std::string text = Trim(item.string_value);
    if (text.empty()) continue;
    samples.push_back(TruncateCharsEllipsis(text, 120));
  }
  if (samples.empty()) return job;
  if (max_samples > 0 && samples.size() > static_cast<size_t>(max_samples)) {
    samples.erase(samples.begin(),
                  samples.end() - static_cast<std::ptrdiff_t>(max_samples));
  }

  // Reserve this attempt before releasing the lock / calling the model.
  SetNumber(&meta, "last_reflect_at", static_cast<double>(now));
  SetNumber(&meta, "commits_at_last_reflect", commits);
  SaveMemoryFile(user_dir, root);

  std::string user_prompt;
  user_prompt += "当前 AI 画像：\n";
  bool any = false;
  if (const JsonValue* entries = root.Find("ai_memories");
      entries && entries->IsArray()) {
    for (const JsonValue& entry : entries->array_value) {
      if (!entry.IsObject()) continue;
      const std::string cat = GetString(&entry, "category");
      const std::string text = Trim(GetString(&entry, "text"));
      if (text.empty()) continue;
      user_prompt += "- [" + (cat.empty() ? std::string("偏好") : cat) +
                     "] " + text + "\n";
      any = true;
    }
  }
  if (!any) user_prompt += "（暂无）\n";
  user_prompt += "\n手动记忆（不可覆盖，也不要重复）：\n";
  any = false;
  if (const JsonValue* entries = root.Find("memories");
      entries && entries->IsArray()) {
    for (const JsonValue& entry : entries->array_value) {
      if (!entry.IsObject()) continue;
      const std::string cat = GetString(&entry, "category");
      const std::string text = Trim(GetString(&entry, "text"));
      if (text.empty()) continue;
      user_prompt += "- [" + (cat.empty() ? std::string("偏好") : cat) +
                     "] " + text + "\n";
      any = true;
    }
  }
  if (!any) user_prompt += "（暂无）\n";

  const int chars = static_cast<int>(GetNumber(&stats, "chars"));
  const double avg = commits > 0 ? static_cast<double>(chars) / commits : 0;
  user_prompt += "\n本地统计：\n";
  user_prompt += "commits=" + std::to_string(commits) +
                 " chars=" + std::to_string(chars) +
                 " avg_len=" + std::to_string(avg) +
                 " ending_punct=" +
                 std::to_string(
                     static_cast<int>(GetNumber(&stats, "ending_punct"))) +
                 " english_words=" +
                 std::to_string(static_cast<int>(
                     GetNumber(&stats, "english_words"))) + "\n";
  if (const JsonValue* particles = stats.Find("particle_counts")) {
    auto top = TopCounts(*particles, 6);
    if (!top.empty()) {
      user_prompt += "top_particles=" + JoinPairs(top, "、") + "\n";
    }
  }
  if (const JsonValue* ngrams = stats.Find("ngrams")) {
    auto top = TopCounts(*ngrams, 10, 2);
    if (!top.empty()) {
      user_prompt += "top_ngrams=" + JoinPairs(top, "、") + "\n";
    }
  }
  user_prompt += "\n最近上屏记录（每行一条，仅作证据，不要把原文写进画像）：\n";
  for (const std::string& sample : samples) {
    user_prompt += sample + "\n";
  }

  job.needed = true;
  job.system_prompt = ReflectionSystemPrompt();
  job.user_prompt = user_prompt;
  return job;
}

bool ApplyAiReflection(const std::string& user_dir,
                       const std::string& model_output,
                       std::string* error) {
  auto fail = [&](const std::string& message) {
    if (error) *error = message;
    return false;
  };
  std::string body = Trim(model_output);
  if (body.rfind("```", 0) == 0) {
    size_t newline = body.find('\n');
    if (newline == std::string::npos) return fail("empty reflection output");
    body = Trim(body.substr(newline + 1));
    if (body.size() >= 3 && body.compare(body.size() - 3, 3, "```") == 0) {
      body = Trim(body.substr(0, body.size() - 3));
    }
  }
  size_t first = body.find('{');
  size_t last = body.rfind('}');
  if (first == std::string::npos || last == std::string::npos ||
      last < first) {
    return fail("no JSON object in reflection output");
  }
  JsonValue parsed;
  std::string parse_error;
  if (!ParseJson(body.substr(first, last - first + 1), &parsed,
                 &parse_error)) {
    return fail("invalid JSON: " + parse_error);
  }
  if (!parsed.IsObject()) return fail("reflection JSON is not an object");
  const JsonValue* memories = parsed.Find("memories");
  if (!memories || !memories->IsArray()) {
    return fail("reflection JSON missing memories array");
  }

  std::lock_guard<std::mutex> lock(g_memory_mutex);
  JsonValue root = LoadMemoryFile(user_dir);
  std::vector<std::string> manual_texts;
  if (const JsonValue* manual = root.Find("memories");
      manual && manual->IsArray()) {
    for (const JsonValue& entry : manual->array_value) {
      if (entry.IsObject()) {
        manual_texts.push_back(Trim(GetString(&entry, "text")));
      }
    }
  }
  JsonValue ai_list;
  ai_list.type = JsonValue::Type::kArray;
  std::unordered_set<std::string> seen;
  const auto& categories = ReflectionCategories();
  for (const JsonValue& item : memories->array_value) {
    if (!item.IsObject()) continue;
    const std::string category = Trim(GetString(&item, "category"));
    std::string text = Trim(GetString(&item, "text"));
    if (text.empty()) continue;
    if (std::find(categories.begin(), categories.end(), category) ==
        categories.end()) {
      continue;
    }
    text = TruncateCharsEllipsis(text, 100);
    if (std::find(manual_texts.begin(), manual_texts.end(), text) !=
        manual_texts.end()) {
      continue;
    }
    if (!seen.insert(text).second) continue;
    JsonValue entry;
    entry.type = JsonValue::Type::kObject;
    entry.object_value["category"].type = JsonValue::Type::kString;
    entry.object_value["category"].string_value = category;
    entry.object_value["text"].type = JsonValue::Type::kString;
    entry.object_value["text"].string_value = text;
    ai_list.array_value.push_back(std::move(entry));
    if (ai_list.array_value.size() >= 10) break;
  }
  JsonValue& target =
      EnsureMember(&root, "ai_memories", JsonValue::Type::kArray);
  target = std::move(ai_list);
  JsonValue& meta =
      EnsureMember(&root, "profile_meta", JsonValue::Type::kObject);
  SetNumber(&meta, "reflections", GetNumber(&meta, "reflections") + 1);
  SetNumber(&root, "updated", static_cast<double>(NowEpoch()));
  SaveMemoryFile(user_dir, root);
  if (error) error->clear();
  return true;
}

}  // namespace aic
