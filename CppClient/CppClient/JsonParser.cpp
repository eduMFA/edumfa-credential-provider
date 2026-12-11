/* * * * * * * * * * * * * * * * * * * * *
**
** Copyright 2025 NetKnights GmbH
** Copyright 2026 Helsinki Systems GmbH
** Author: Nils Behlen
**
**    Licensed under the Apache License, Version 2.0 (the "License");
**    you may not use this file except in compliance with the License.
**    You may obtain a copy of the License at
**
**        http://www.apache.org/licenses/LICENSE-2.0
**
**    Unless required by applicable law or agreed to in writing, software
**    distributed under the License is distributed on an "AS IS" BASIS,
**    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
**    See the License for the specific language governing permissions and
**    limitations under the License.
**
** * * * * * * * * * * * * * * * * * * */

#include <regex>
#include <optional>
#include <sstream>
#include <iomanip>
#include <ctime>
#include "Convert.h"
#include "JsonParser.h"
#include "Logger.h"
#include "nlohmann/json.hpp"
#include "FIDOSignRequest.h"

using json = nlohmann::json;
using namespace std;

// Convert time_t to ISO 8601 String (e.g., "2025-12-11T14:30:00Z")
std::string TimeToISOString(time_t t)
{
	if (t == 0) return "";
	std::tm tm_buf;
	gmtime_s(&tm_buf, &t); // Thread-safe gmtime on Windows
	std::stringstream ss;
	ss << std::put_time(&tm_buf, "%Y-%m-%dT%H:%M:%SZ");
	return ss.str();
}

// Convert ISO 8601 String back to time_t
std::optional<time_t> ISOStringToTime(const std::string& iso)
{
	if (iso.empty()) return std::nullopt;
	std::tm tm_buf = { 0 };
	std::istringstream ss(iso);
	ss >> std::get_time(&tm_buf, "%Y-%m-%dT%H:%M:%SZ");

	if (ss.fail()) return std::nullopt;

	return _mkgmtime(&tm_buf); // _mkgmtime is the inverse of gmtime (UTC)
}

void ParseVersionString(const std::string& version, EduMFAResponse& response)
{
	int major = 0, minor = 0, patch = 0;
	std::string suffix;

	// Cut off at the first '+', if present
	std::string mainVersion = version;
	size_t plusPos = version.find('+');
	if (plusPos != std::string::npos)
	{
		mainVersion = version.substr(0, plusPos);
	}

	// Improved regex: matches 3.10, 3.10.dev1, 3.10.2, 3.10.2.beta, 3.10.2dev1, etc.
	// At most 9 digits per number, so stoi can't overflow.
	static const std::regex re(
		R"(^\s*(\d{1,9})\.(\d{1,9})(?:\.(\d{1,9}))?(?:[.\-]?([a-zA-Z0-9][a-zA-Z0-9._-]*))?\s*$)");
	std::smatch match;
	if (std::regex_match(mainVersion, match, re))
	{
		major = std::stoi(match[1]);
		minor = std::stoi(match[2]);
		if (match[3].matched)
			patch = std::stoi(match[3]);
		else
			patch = 0;
		if (match[4].matched)
			suffix = match[4];
		else
			suffix.clear();
	}
	response.eduMFAVersionMajor = major;
	response.eduMFAVersionMinor = minor;
	response.eduMFAVersionPatch = patch;
	response.eduMFAVersionSuffix = suffix;
}

// The Get*Or* helpers never throw. Non-objects and missing or wrong-typed fields return the default.
int GetIntOrZero(const json& input, const string& fieldName)
{
	auto it = input.find(fieldName);
	if (it != input.end() && it->is_number_integer())
	{
		return it->get<int>();
	}
	return 0;
}

string GetStringOrEmpty(const json& input, const string& fieldName)
{
	auto it = input.find(fieldName);
	if (it != input.end() && it->is_string())
	{
		return it->get<string>();
	}
	return "";
}

bool GetBoolOrFalse(const json& input, const string& fieldName)
{
	auto it = input.find(fieldName);
	if (it != input.end() && it->is_boolean())
	{
		return it->get<bool>();
	}
	return false;
}

json ParseJson(std::string input)
{
	json jRoot;
	try
	{
		jRoot = json::parse(input);
	}
	catch (const json::parse_error& e)
	{
		EDUMFADebug(e.what());
		return nullptr;
	}
	// Callers index into the root with operator[], which throws on non-objects
	if (!jRoot.is_object())
	{
		EDUMFADebug("JSON root is not an object");
		return nullptr;
	}
	return jRoot;
}

static HRESULT ParseResponseObject(json& jRoot, EduMFAResponse& response)
{
	if (jRoot.contains("result"))
	{
		auto& jResult = jRoot["result"];

		response.value = GetBoolOrFalse(jResult, "value");
		response.status = GetBoolOrFalse(jResult, "status");

		string authStatus = GetStringOrEmpty(jResult, "authentication");
		if (!authStatus.empty())
		{
			if (authStatus == "ACCEPT")
			{
				response.authenticationStatus = AuthenticationStatus::ACCEPT;
			}
			else if (authStatus == "REJECT")
			{
				response.authenticationStatus = AuthenticationStatus::REJECT;
			}
			else if (authStatus == "CHALLENGE")
			{
				response.authenticationStatus = AuthenticationStatus::CHALLENGE;
			}
		}

		if (jResult.contains("error"))
		{
			auto& jError = jResult["error"];
			response.errorCode = GetIntOrZero(jError, "code");
			response.errorMessage = GetStringOrEmpty(jError, "message");
		}
	}
	else
	{
		EDUMFADebug("Reponse did not contain 'result'");
		return EDUMFA_JSON_PARSE_ERROR;
	}

	auto& jDetail = jRoot["detail"];

	response.isEnrollCancellable = GetBoolOrFalse(jDetail, "enroll_via_multichallenge_optional");
	response.isEnrollViaMultichallenge = GetBoolOrFalse(jDetail, "enroll_via_multichallenge");

	// Passkey challenge
	auto& passkey = jDetail["passkey"];
	if (!passkey.empty())
	{
		response.passkeyChallenge = FIDOSignRequest(
			GetStringOrEmpty(passkey, "challenge"), GetStringOrEmpty(passkey, "rpId"),
			GetStringOrEmpty(passkey, "user_verification"), GetStringOrEmpty(passkey, "transaction_id"),
			GetStringOrEmpty(passkey, "message"), "passkey");
	}

	response.message = GetStringOrEmpty(jDetail, "message");

	auto username = GetStringOrEmpty(jDetail, "username");
	if (!username.empty())
	{
		response.username = username;
	}

	// Multi-challenge
	auto& multiChallenge = jDetail["multi_challenge"];
	if (!multiChallenge.empty())
	{
		response.transactionId = GetStringOrEmpty(jDetail, "transaction_id");
		response.preferredMode = GetStringOrEmpty(jDetail, "preferred_client_mode");

		for (auto& challenge : multiChallenge.items())
		{
			json jChallenge = challenge.value();
			if (jChallenge.contains("passkey_registration"))
			{
				auto& pkreg = jChallenge["passkey_registration"];
				auto& rp = pkreg["rp"];

				auto registrationRequest = FIDORegistrationRequest();
				registrationRequest.rpId = GetStringOrEmpty(rp, "id");
				registrationRequest.rpName = GetStringOrEmpty(rp, "name");
				auto& user = pkreg["user"];
				registrationRequest.userName = GetStringOrEmpty(user, "name");
				registrationRequest.userDisplayName = GetStringOrEmpty(user, "displayName");
				registrationRequest.userId = GetStringOrEmpty(user, "id");

				registrationRequest.challenge = GetStringOrEmpty(pkreg, "challenge");
				registrationRequest.transactionId = GetStringOrEmpty(jChallenge, "transaction_id");
				registrationRequest.serial = GetStringOrEmpty(jChallenge, "serial");
				registrationRequest.type = "passkey";
				auto& authenticatorSelection = pkreg["authenticatorSelection"];
				if (authenticatorSelection.is_object())
				{
					for (auto& item : authenticatorSelection.items())
					{
						string key = item.key();
						json value = item.value();
						if (key == "residentKey")
						{
							registrationRequest.residentKey = value == "required";
						}
						else if (key == "userVerification")
						{
							registrationRequest.userVerification = value == "required";
						}
						else if (key == "requireResidentKey")
						{
							registrationRequest.residentKey = value.is_boolean() && value.get<bool>();
						}
					}
				}
				else
				{
					EDUMFADebug(
						"authenticatorSelection in passkey_registration was expected to be object, but was not.");
				}
				// PubKeyCredParams
				auto& pubKeyCredParams = pkreg["pubKeyCredParams"];
				if (pubKeyCredParams.is_array())
				{
					for (const auto& item : pubKeyCredParams)
					{
						// COSE alg 0 is reserved, so 0 means missing
						const std::string type = GetStringOrEmpty(item, "type");
						const int alg = GetIntOrZero(item, "alg");
						if (!type.empty() && alg != 0)
						{
							registrationRequest.pubKeyCredParams.emplace_back(type, alg);
						}
						else
						{
							EDUMFADebug("Warning: Skipping malformed element in pubKeyCredParams array.");
						}
					}
				}
				else
				{
					EDUMFADebug("pubKeyCredParams in passkey_registration was expected to be array, but was not.");
				}

				response.passkeyRegistration = registrationRequest;
			}
			else
			{
				// Standard challenge
				string type = GetStringOrEmpty(jChallenge, "type");
				Challenge c;
				c.type = type;
				c.message = GetStringOrEmpty(jChallenge, "message");
				c.serial = GetStringOrEmpty(jChallenge, "serial");
				c.transactionId = GetStringOrEmpty(jChallenge, "transaction_id");
				c.image = GetStringOrEmpty(jChallenge, "image");

				if (type == "webauthn")
				{
					auto& jSignRequest = jChallenge["attributes"]["webAuthnSignRequest"];
					vector<AllowCredential> allowCredentials;
					for (auto& tmp : jSignRequest["allowCredentials"])
					{
						AllowCredential ac;
						ac.id = GetStringOrEmpty(tmp, "id");
						ac.type = GetStringOrEmpty(tmp, "type");
						for (auto& transport : tmp["transports"])
						{
							if (transport.is_string())
							{
								ac.transports.push_back(transport.get<string>());
							}
						}
						allowCredentials.push_back(ac);
					}
					FIDOSignRequest signRequest;
					signRequest.challenge = GetStringOrEmpty(jSignRequest, "challenge");
					signRequest.rpId = GetStringOrEmpty(jSignRequest, "rpId");
					signRequest.userVerification = GetStringOrEmpty(jSignRequest, "userVerification");
					signRequest.timeout = GetIntOrZero(jSignRequest, "timeout");
					signRequest.allowCredentials = allowCredentials;
					signRequest.type = "webauthn";
					c.fidoSignRequest = signRequest;
				}
				else if (type == "passkey")
				{
					FIDOSignRequest signRequest;
					signRequest.type = "passkey";
					signRequest.challenge = GetStringOrEmpty(jChallenge, "challenge");
					signRequest.userVerification = GetStringOrEmpty(jChallenge, "userVerification");
					signRequest.rpId = GetStringOrEmpty(jChallenge, "rpId");
					auto cred_id = GetStringOrEmpty(jChallenge, "credential_id");
					if (!cred_id.empty())
					{
						AllowCredential ac;
						ac.id = cred_id;
						signRequest.allowCredentials.push_back(ac);
					}
					c.fidoSignRequest = signRequest;
				}
				response.challenges.push_back(c);
			}
		}
	}

	// Version
	// Without a version the response keeps its default
	const std::string version = GetStringOrEmpty(jRoot, "versionnumber");
	if (!version.empty())
	{
		ParseVersionString(version, response);
	}

	return S_OK;
}

HRESULT JsonParser::ParseResponse(std::string serverResponse, EduMFAResponse& response)
{
	EDUMFADebug(__FUNCTION__);
	auto jRoot = ParseJson(serverResponse);
	if (jRoot == nullptr) return EDUMFA_JSON_PARSE_ERROR;

	// An unexpected structure throws, for example operator[] on a non-object. Treat that as a malformed response.
	try
	{
		return ParseResponseObject(jRoot, response);
	}
	catch (const std::exception& e)
	{
		EDUMFAError("Malformed server response: " + std::string(e.what()));
		// Reset the half-parsed response, because callers may still read it
		response = EduMFAResponse{};
		return EDUMFA_JSON_PARSE_ERROR;
	}
}

std::string JsonParser::PrettyFormatJson(std::string input)
{
	json jRoot;
	try
	{
		jRoot = json::parse(input);
	}
	catch (const json::parse_error& e)
	{
		EDUMFADebug(e.what());
		return input;
	}
	return jRoot.dump(JSON_DUMP_INDENTATION);
}

bool JsonParser::IsStillActiveOfflineToken(const std::string& input)
{
	json jRoot;
	try
	{
		jRoot = json::parse(input);
	}
	catch (const json::parse_error& e)
	{
		EDUMFADebug(e.what());
		return true;
	}

	if (jRoot.contains("result"))
	{
		auto& jResult = jRoot["result"];
		if (jResult.contains("error"))
		{
			return GetIntOrZero(jResult["error"], "code") != 905;
		}
	}

	return true;
}

// Skips non-string values
static void ReadOfflineOTPs(const json& jResponse, OfflineData& data)
{
	for (const auto& item : jResponse.items())
	{
		if (item.value().is_string())
		{
			data.offlineOTPs.try_emplace(item.key(), item.value().get<string>());
		}
	}
}

HRESULT ParseOfflineDataItem(json jRoot, OfflineData& data)
{
	if (!jRoot.is_object())
	{
		EDUMFADebug("Offline data item is not an object");
		return EDUMFA_JSON_PARSE_ERROR;
	}

	// General info independent of token type
	data.refilltoken = GetStringOrEmpty(jRoot, "refilltoken");
	data.username = GetStringOrEmpty(jRoot, "username");

	std::string expStr = GetStringOrEmpty(jRoot, "expiration_date");
	if (!expStr.empty())
	{
		auto parsedTime = ISOStringToTime(expStr);
		if (parsedTime.has_value())
		{
			data.expiration = parsedTime.value();
		}
		else
		{
			EDUMFADebug("Failed to parse ISO 8601 expiration_date: " + expStr);
			// Fallback if parsing fails to avoid accidentally defaulting to 0 (never expires) blindly
			data.expiration = (time_t)GetIntOrZero(jRoot, "expiration");
		}
	}
	else
	{
		// Fallback: Read old integer format
		data.expiration = (time_t)GetIntOrZero(jRoot, "expiration");
	}

	// Token type specific info
	auto& response = jRoot["response"];
	if (!response.is_object())
	{
		EDUMFADebug("Offline data item did not contain 'response'");
		return EDUMFA_JSON_PARSE_ERROR;
	}

	const bool isWebAuthn =
		response.contains("credentialId") && response.contains("rpId") && response.contains("pubKey");
	if (isWebAuthn)
	{
		data.pubKey = GetStringOrEmpty(response, "pubKey");
		data.credId = GetStringOrEmpty(response, "credentialId");
		data.rpId = GetStringOrEmpty(response, "rpId");
		data.userId = GetStringOrEmpty(response, "userId");
	}
	else // HOTP
	{
		ReadOfflineOTPs(response, data);
		// count (max stored otps)
		const std::string count = GetStringOrEmpty(jRoot, "count");
		if (!count.empty())
		{
			try
			{
				data.count = stoi(count);
			}
			catch (const std::exception& e)
			{
				EDUMFADebug(e.what());
			}
		}
	}

	// Try to get the serial - if the data is coming from the save file, the serial will be set
	data.serial = GetStringOrEmpty(jRoot, "serial");
	return S_OK;
}

HRESULT JsonParser::ParseOfflineDataItemFromString(std::string input, OfflineData& data)
{
	auto j = ParseJson(input);
	return ParseOfflineDataItem(j, data);
}

std::string JsonParser::OfflineDataToString(std::vector<OfflineData> data)
{
	// The data can be empty if a webauthn token has been removed as offline token.
	if (data.empty()) return "";
	json::array_t jArray;

	for (auto& item : data)
	{
		// General information not specific to token type
		json jElement;
		jElement["refilltoken"] = item.refilltoken;
		jElement["serial"] = item.serial;
		jElement["username"] = item.username;
		jElement["expiration_date"] = TimeToISOString(item.expiration);

		const bool isWebAuthn = !item.pubKey.empty() && !item.credId.empty() && !item.rpId.empty();
		json jResponse; // token type specific offline data is listed in the "response" object

		if (isWebAuthn)
		{
			jResponse["pubKey"] = item.pubKey;
			jResponse["credentialId"] = item.credId;
			jResponse["rpId"] = item.rpId;
			jResponse["userId"] = item.userId;
		}
		else // HOTP
		{
			jElement["count"] = to_string(item.offlineOTPs.size());
			for (auto& otpEntry : item.offlineOTPs)
			{
				jResponse[otpEntry.first] = otpEntry.second;
			}
		}

		jElement["response"] = jResponse;
		jArray.push_back(jElement);
	}

	json jRoot;
	jRoot["offline"] = jArray;

	return jRoot.dump(4);
}

std::vector<OfflineData> JsonParser::ParseFileContentsForOfflineData(std::string input)
{
	EDUMFADebug(__FUNCTION__);
	auto j = ParseJson(input);

	std::vector<OfflineData> ret;

	auto& jOffline = j["offline"];

	if (jOffline.is_array())
	{
		for (auto const& item : jOffline)
		{
			OfflineData d;
			ParseOfflineDataItem(item, d);
			ret.push_back(d);
		}
	}
	return ret;
}

std::vector<OfflineData> JsonParser::ParseResponseForOfflineData(std::string serverResponse)
{
	EDUMFADebug(__FUNCTION__);
	std::vector<OfflineData> ret;
	auto jRoot = ParseJson(serverResponse);
	if (jRoot == nullptr) return ret;

	auto& jAuthItems = jRoot["auth_items"];
	if (!jAuthItems.is_object()) return ret;

	// Get the serial to add to the data
	string serial = GetStringOrEmpty(jRoot["detail"], "serial");

	auto& jOffline = jAuthItems["offline"];

	if (!jOffline.is_array() || jOffline.size() < 1)
	{
		return ret;
	}

	for (const auto& jItem : jOffline)
	{
		OfflineData newData;
		if (ParseOfflineDataItem(jItem, newData) == S_OK)
		{
			if (newData.serial.empty())
			{
				// Add the serial explicitly if it is not part of the 'offline' section of the response,
				// but a serial is required for refill later
				newData.serial = serial;
			}

			ret.push_back(newData);
			EDUMFADebug("Received offline data for user '" + newData.username + "'");
		}
	}
	return ret;
}

std::string JsonParser::GetRefilltoken(std::string input)
{
	auto jRoot = ParseJson(input);
	if (jRoot == nullptr) return "";
	try
	{
		json jOffline = jRoot["auth_items"]["offline"].at(0);
		return GetStringOrEmpty(jOffline, "refilltoken");
	}
	catch (const std::exception& e)
	{
		EDUMFAError(e.what());
		return "";
	}
}

HRESULT JsonParser::ParseRefillResponse(const std::string& in, const std::string& username, OfflineData& data)
{
	EDUMFADebug(__FUNCTION__);
	auto jRoot = ParseJson(in);
	if (jRoot == nullptr) return EDUMFA_JSON_PARSE_ERROR;
	json jOffline;
	try
	{
		jOffline = jRoot["auth_items"]["offline"].at(0);
	}
	catch (const std::exception& e)
	{
		EDUMFADebug(e.what());
		return EDUMFA_JSON_PARSE_ERROR;
	}

	if (jOffline == nullptr) return EDUMFA_JSON_PARSE_ERROR;

	if (jOffline.contains("response") && jOffline["response"].is_object())
	{
		ReadOfflineOTPs(jOffline["response"], data);
	}
	else
	{
		EDUMFADebug("'Reponse' field missing in OfflineRefill response");
		return E_FAIL;
	}

	if (jOffline.contains("refilltoken"))
	{
		data.refilltoken = GetStringOrEmpty(jOffline, "refilltoken");
	}
	else
	{
		EDUMFADebug("Missing refill token in server response.");
		data.refilltoken = "";
	}
	data.username = username;
	return S_OK;
}

bool JsonParser::ParsePollTransaction(std::string input)
{
	auto jRoot = ParseJson(input);
	if (jRoot == nullptr) return false;

	if (jRoot.contains("result"))
	{
		return GetBoolOrFalse(jRoot["result"], "value");
	}
	else
	{
		EDUMFADebug("PollTransaction response did not contain result");
	}

	return false;
}