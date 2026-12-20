#include "config.h"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <rime/common.h>
#include <rime/config.h>
#include <rime_api.h>

namespace aic {

namespace {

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

std::string SanitizeHeaderValue(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    if (c != '\r' && c != '\n') {
      out.push_back(c);
    }
  }
  return out;
}

std::string ExpandEnvReference(const std::string& value) {
  // Supports "env:VARIABLE_NAME" and "$VARIABLE_NAME".
  std::string name;
  if (value.rfind("env:", 0) == 0) {
    name = value.substr(4);
  } else if (!value.empty() && value[0] == '$') {
    name = value.substr(1);
  } else {
    return value;
  }
  if (name.empty()) {
    return std::string();
  }
  const char* env = std::getenv(name.c_str());
  return env ? std::string(env) : std::string();
}

int Clamp(int value, int low, int high) {
  return std::max(low, std::min(high, value));
}

double Clamp(double value, double low, double high) {
  return std::max(low, std::min(high, value));
}

std::string ReadSecretFile(const std::string& user_dir,
                           const std::string& file) {
  std::filesystem::path path(file);
  if (path.is_relative()) {
    path = std::filesystem::path(user_dir) / path;
  }
  std::ifstream stream(path);
  if (!stream) {
    return std::string();
  }
  std::stringstream buffer;
  buffer << stream.rdbuf();
  return Trim(buffer.str());
}

}  // namespace

const std::string& DefaultSystemPrompt() {
  static const std::string kPrompt = R"PROMPT(你是中文拼音输入法的整句候选引擎。用户输入一段拼音（可能含少量错拼、模糊音或夹杂英文），请还原成最自然、通顺、符合语境的简体中文。

核心规则：
1. 整句优先：先通读整段拼音，结合“上文”判断完整意思和句法，再决定每个字词；不要只贪图开头的高频词而让整句不通。中文词之间不要输出空格。
2. 逐音节对应：每个音节都必须有对应的汉字，不能漏掉、增加或调换音节。“音节：”只是把拼音按音节用空格分开，空格不是词的分隔；请跨音节合并成自然词语。
3. 同音选词：根据搭配、句法和语境选最自然的字词（如 在/再、做/作、的/地/得、那/哪、他/她/它、是/事、有/又），优先组成常用搭配（如 you wenti→有问题、mohu ying→模糊音），不要拆成单字硬拼。
4. 模糊音与错拼：支持 ü 的 v 写法（lv/lu→旅/绿、nv/nu→女、lve/lue→略、nve/nue→虐）。字面音节拼出的词生硬或不成词时，可纠正常见模糊音 z/zh、c/ch、s/sh、an/ang、en/eng、in/ing、ian/iang、uan/uang（如 cifang→吃饭、shiping→视频、senme→什么），并修复明显的相邻键误按或字母换位（如 xiao hogn shu→小红书）；字面本身通顺时不要乱改。第一步不要做 n↔l、f↔h 这类高冲突替换。
5. 英文与代码：英文单词、缩写、品牌名、命令、变量名、URL、数字保持原样和大小写，不翻译；原文中英之间的空格保留，不要额外增删。没有元音的聊天缩写/网络缩写（如 dbq、yyds、xswl、bhys、u1s1）原样保留。can、you、he、long、to、in、man 等形似拼音的英文词按句法判断，明显构成英文短语时保持英文（如 can you → can you）。
6. 不扩写不缩水：候选必须是完整、自然、常用的词句；短输入只给对应长度的常用词/短语，不要扩成完整句子，也不要给半句话。不要生造词或使用谐音梗（如把“什么”写成“神马”）。
7. 不添加原文没有的标点、空格或语气词；数字用常见写法。
8. “上文”只用于判断语境和消歧，输出只包含当前拼音对应的内容，不要重复或续写上文。
9. 只输出结果本身，不要输出“拼音：”“结果：”等标签。

参考示例（仅示范，不要输出标签）：
ni lai zi ji kan kan → 你来自己看看
zhe ge fang an xu yao zai tao lun yi xia → 这个方案需要再讨论一下
wo ye bu zhi dao xiao guo zheng bu zheng chang → 我也不知道效果正不正常
zhe ge you wen ti → 这个有问题
wo men qu ci fang ba → 我们去吃饭吧
mo hu ying de you xian ji → 模糊音的优先级
zhe si sen me qing kuang → 这是什么情况
kan shi ping you shen me shi ji ying xiang → 看视频有什么实际影响
xiao hogn shu shang kan yi xia → 小红书上看一下
zhe ge dbq wo gang kan dao → 这个 dbq 我刚看到
wo gang push le new build ming tian kan yi xia metrics → 我刚 push 了 new build 明天看一下 metrics
can you qu na can → can you 去拿餐
nihao zheshi shenme → 你好这是什么
)PROMPT";
  return kPrompt;
}

std::string ResolveUserDataDir() {
  RimeApi* api = rime_get_api();
  if (api != nullptr && api->get_user_data_dir) {
    const char* dir = api->get_user_data_dir();
    if (dir && *dir) {
      return std::string(dir);
    }
  }
  const char* home = std::getenv("HOME");
  if (home && *home) {
    return std::string(home) + "/Library/Rime";
  }
  return ".";
}

AiConfig LoadConfigFromUserDir(const std::string& user_dir) {
  AiConfig cfg;
  const std::string path = user_dir + "/ai_candidate.yaml";

  rime::Config file;
  if (!file.LoadFromFile(std::filesystem::path(path))) {
    cfg.error = "无法读取配置文件 " + path;
    return cfg;
  }

  bool bool_value = false;
  int int_value = 0;
  double double_value = 0.0;
  std::string string_value;

  cfg.enabled = true;
  if (file.GetBool("enabled", &bool_value)) {
    cfg.enabled = bool_value;
  }

  if (file.GetString("provider", &string_value)) {
    cfg.provider = Trim(string_value);
    std::transform(cfg.provider.begin(), cfg.provider.end(),
                   cfg.provider.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (cfg.provider == "claude" || cfg.provider == "anthropic-messages") {
      cfg.provider = "anthropic";
    } else if (cfg.provider == "openai-chat" ||
               cfg.provider == "openai-compatible") {
      cfg.provider = "openai";
    }
  }
  if (cfg.provider != "openai" && cfg.provider != "anthropic") {
    cfg.enabled = false;
    cfg.error = "provider 必须是 openai 或 anthropic，当前为 '" +
                cfg.provider + "'";
    return cfg;
  }

  if (file.GetString("api_url", &string_value)) {
    cfg.api_url = Trim(string_value);
  }
  if (cfg.api_url.empty()) {
    cfg.api_url = cfg.IsAnthropic()
                      ? "https://api.anthropic.com/v1/messages"
                      : "https://api.openai.com/v1/chat/completions";
  }

  if (file.GetString("model", &string_value)) {
    cfg.model = Trim(string_value);
  }
  if (cfg.model.empty()) {
    cfg.enabled = false;
    cfg.error = "配置缺少 model";
    return cfg;
  }

  if (file.GetString("api_key", &string_value)) {
    cfg.api_key = Trim(string_value);
    if (cfg.api_key.rfind("env:", 0) == 0 || cfg.api_key.rfind("$", 0) == 0) {
      cfg.api_key = ExpandEnvReference(cfg.api_key);
    }
  }
  if (cfg.api_key.empty() && file.GetString("api_key_file", &string_value)) {
    cfg.api_key = ReadSecretFile(user_dir, Trim(string_value));
  }
  cfg.api_key = SanitizeHeaderValue(cfg.api_key);
  if (cfg.api_key.empty()) {
    cfg.enabled = false;
    cfg.error =
        "配置缺少 api_key（可直接填写，或使用 api_key_file / env:变量名）";
    return cfg;
  }

  if (file.GetInt("debounce_ms", &int_value)) {
    cfg.debounce_ms = Clamp(int_value, 0, 10000);
  }
  if (file.GetInt("min_input_length", &int_value)) {
    cfg.min_input_length = Clamp(int_value, 1, 64);
  }
  if (file.GetInt("max_input_length", &int_value)) {
    cfg.max_input_length = Clamp(int_value, cfg.min_input_length, 512);
  }
  if (file.GetString("position", &string_value)) {
    cfg.position = Trim(string_value);
    if (cfg.position != "first" && cfg.position != "last") {
      cfg.position = "first";
    }
  }
  if (file.GetInt("result_count", &int_value)) {
    cfg.result_count = Clamp(int_value, 1, 9);
  }
  if (file.GetInt("multi_min_input_length", &int_value)) {
    cfg.multi_min_input_length = Clamp(int_value, 0, 512);
  }
  if (file.GetDouble("quality", &double_value)) {
    cfg.quality = Clamp(double_value, -1e12, 1e12);
  }
  if (file.GetString("comment", &string_value)) {
    if (!Trim(string_value).empty()) {
      cfg.comment = Trim(string_value);
    }
  }
  if (file.GetInt("timeout_ms", &int_value)) {
    cfg.timeout_ms = Clamp(int_value, 500, 120000);
  }
  if (file.GetInt("connect_timeout_ms", &int_value)) {
    cfg.connect_timeout_ms = Clamp(int_value, 200, 60000);
  }
  if (file.GetInt("max_tokens", &int_value)) {
    cfg.max_tokens = Clamp(int_value, 1, 4096);
  }
  if (file.GetDouble("temperature", &double_value)) {
    cfg.temperature =
        double_value < 0 ? -1.0 : Clamp(double_value, 0.0, 2.0);
  }
  if (file.GetString("thinking", &string_value)) {
    std::string thinking = Trim(string_value);
    std::transform(thinking.begin(), thinking.end(), thinking.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (thinking == "off" || thinking == "disabled" || thinking == "false" ||
        thinking == "0" || thinking == "none") {
      cfg.thinking = "disabled";
    } else if (thinking == "on" || thinking == "enabled" ||
               thinking == "true" || thinking == "1") {
      cfg.thinking = "enabled";
    } else {
      cfg.thinking.clear();  // "auto" / empty: decide per endpoint
    }
  }
  if (file.GetString("reasoning_effort", &string_value)) {
    cfg.reasoning_effort = Trim(string_value);
  }
  if (file.GetInt("context_chars", &int_value)) {
    cfg.context_chars = Clamp(int_value, 0, 400);
  }
  if (file.GetInt("max_output_chars", &int_value)) {
    cfg.max_output_chars = Clamp(int_value, 1, 2000);
  }
  if (file.GetString("system_prompt", &string_value)) {
    cfg.system_prompt = Trim(string_value);
  }
  if (cfg.system_prompt.empty()) {
    cfg.system_prompt = DefaultSystemPrompt();
  }
  if (file.GetBool("debug", &bool_value)) {
    cfg.debug = bool_value;
  }
  if (file.GetBool("auto_learn", &bool_value)) {
    cfg.auto_learn = bool_value;
  }
  if (file.GetBool("ai_profile", &bool_value)) {
    cfg.ai_profile = bool_value;
  }
  if (file.GetInt("ai_profile_min_commits", &int_value)) {
    cfg.ai_profile_min_commits = Clamp(int_value, 1, 500);
  }
  if (file.GetInt("ai_profile_interval_minutes", &int_value)) {
    cfg.ai_profile_interval_minutes = Clamp(int_value, 0, 1440);
  }

  cfg.error.clear();
  return cfg;
}

}  // namespace aic
