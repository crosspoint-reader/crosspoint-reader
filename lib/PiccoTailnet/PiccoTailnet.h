#pragma once

#include <string>

namespace freeink {
class SecureHttpClient;
}

namespace piccoTailnet {

enum class JoinStatus { Waiting, NeedsApproval, Joined, Failed };

bool isEnrolled();
bool beginQrJoin();
JoinStatus pollQrJoin(std::string& url);
bool enroll(const std::string& authKey);
bool start(const std::string& serverUrl);
bool stop();
bool configureHttp(freeink::SecureHttpClient& http, const std::string& url, bool useTailscale);

}  // namespace piccoTailnet
