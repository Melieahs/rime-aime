#ifndef RIME_AI_CANDIDATE_HTTP_H_
#define RIME_AI_CANDIDATE_HTTP_H_

#include <atomic>
#include <string>
#include <vector>

namespace aic {

struct HttpResponse {
  bool ok = false;
  long status = 0;
  std::string body;
  std::string error;
};

// Performs an HTTP POST with a JSON body. The call is blocking and is meant
// to run on the plugin's worker thread. When `cancel` turns true, an in-flight
// transfer is aborted through libcurl's progress callback.
HttpResponse HttpPostJson(const std::string& url,
                          const std::vector<std::string>& headers,
                          const std::string& body,
                          int timeout_ms,
                          int connect_timeout_ms,
                          const std::atomic<bool>* cancel);

}  // namespace aic

#endif  // RIME_AI_CANDIDATE_HTTP_H_
