#pragma once

#include <string>

namespace freeink {
class SecureHttpClient;
}

namespace piccoTailnet {

enum class JoinStatus { Waiting, NeedsApproval, Joined, Failed };
enum class StartStatus { Waiting, Connected, Failed };

bool isEnrolled();
bool forget();
bool beginQrJoin();
JoinStatus pollQrJoin(std::string& url);
bool enroll(const std::string& authKey);
void beginSleepBudget();
void endSleepBudget();
bool sleepBudgetExpired();
bool start(const std::string& serverUrl);
bool beginStart(const std::string& serverUrl);
StartStatus pollStart();
bool stop();
bool configureHttp(freeink::SecureHttpClient& http, const std::string& url, bool useTailscale);

}  // namespace piccoTailnet
