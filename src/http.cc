#include "http.h"

#include <curl/curl.h>

#include <mutex>

namespace aic {

namespace {

constexpr size_t kMaxResponseBytes = 4 * 1024 * 1024;

struct WriteState {
  std::string* body = nullptr;
  bool overflow = false;
};

size_t WriteCallback(char* ptr, size_t size, size_t nmemb, void* userdata) {
  WriteState* state = static_cast<WriteState*>(userdata);
  size_t bytes = size * nmemb;
  if (state->body->size() + bytes > kMaxResponseBytes) {
    state->overflow = true;
    return 0;
  }
  state->body->append(ptr, bytes);
  return bytes;
}

int ProgressCallback(void* clientp,
                     curl_off_t /*dltotal*/,
                     curl_off_t /*dlnow*/,
                     curl_off_t /*ultotal*/,
                     curl_off_t /*ulnow*/) {
  const std::atomic<bool>* cancel =
      static_cast<const std::atomic<bool>*>(clientp);
  return (cancel && cancel->load(std::memory_order_relaxed)) ? 1 : 0;
}

void EnsureCurlInitialized() {
  static std::once_flag flag;
  std::call_once(flag, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

// One reusable easy handle per worker thread. curl_easy_reset() clears the
// per-request options but keeps live connections, so consecutive requests from
// the same session reuse the keep-alive connection and skip TLS setup.
struct ThreadCurlHandle {
  CURL* handle = nullptr;
  ThreadCurlHandle() { handle = curl_easy_init(); }
  ~ThreadCurlHandle() {
    if (handle != nullptr) {
      curl_easy_cleanup(handle);
    }
  }
};

}  // namespace

HttpResponse HttpPostJson(const std::string& url,
                          const std::vector<std::string>& headers,
                          const std::string& body,
                          int timeout_ms,
                          int connect_timeout_ms,
                          const std::atomic<bool>* cancel) {
  EnsureCurlInitialized();
  HttpResponse response;

  thread_local ThreadCurlHandle holder;
  CURL* curl = holder.handle;
  if (!curl) {
    holder.handle = curl_easy_init();
    curl = holder.handle;
  }
  if (!curl) {
    response.error = "curl_easy_init failed";
    return response;
  }
  curl_easy_reset(curl);

  struct curl_slist* header_list = nullptr;
  for (const std::string& header : headers) {
    header_list = curl_slist_append(header_list, header.c_str());
  }

  WriteState state;
  state.body = &response.body;

  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_POST, 1L);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                   static_cast<curl_off_t>(body.size()));
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
  curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "rime-aime/0.1");
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms));
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                   static_cast<long>(connect_timeout_ms));
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &state);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ProgressCallback);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

  CURLcode code = curl_easy_perform(curl);
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response.status);

  if (code == CURLE_OK && !state.overflow) {
    response.ok = response.status >= 200 && response.status < 300;
    if (!response.ok) {
      response.error = "HTTP " + std::to_string(response.status);
    }
  } else if (state.overflow) {
    response.error = "response body too large";
  } else if (code == CURLE_ABORTED_BY_CALLBACK) {
    response.error = "cancelled";
  } else {
    response.error = curl_easy_strerror(code);
  }

  if (header_list) {
    curl_slist_free_all(header_list);
  }
  return response;
}

}  // namespace aic
