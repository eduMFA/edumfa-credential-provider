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
** * * * * * * * * * * * * * * * * * * * */

#include "EduMFA.h"
#include "Challenge.h"
#include "Convert.h"
#include <thread>
#include <stdexcept>

using namespace std;

constexpr int POLL_THREAD_TIMEOUT_SECONDS = 300; // 5 minutes
constexpr int POLL_THREAD_SLEEP_MILLISECONDS = 500;

// Check if there is a mapping for the given domain or - if not - a default realm is set
HRESULT EduMFA::AppendRealm(std::wstring domain, std::map<std::string, std::string>& parameters)
{
	wstring realm = L"";
	try
	{
		realm = _config.realmMap.at(Convert::ToUpperCase(domain));
	}
	catch (const std::out_of_range& e)
	{
		UNREFERENCED_PARAMETER(e);
		// no mapping - if default domain exists use that
		if (!_config.defaultRealm.empty())
		{
			realm = _config.defaultRealm;
		}
	}

	if (!realm.empty())
	{
		parameters.try_emplace("realm", Convert::ToString(realm));
	}

	return S_OK;
}

HRESULT EduMFA::EvaluateResponse(std::string response, _Inout_ EduMFAResponse& responseObj)
{
	auto offlineData = _parser.ParseResponseForOfflineData(response);
	if (!offlineData.empty())
	{
		for (auto& item : offlineData)
		{
			offlineHandler.AddOfflineData(item);
		}
	}
	HRESULT hr = _parser.ParseResponse(response, responseObj);
	return hr;
}

void EduMFA::PollThread(
	const std::wstring& username,
	const std::wstring& domain,
	const std::wstring& upn,
	const std::string& transactionId,
	std::function<void(const EduMFAResponse&)> callback)
// An exception leaving a std::thread calls std::terminate, which kills LogonUI
try
{
	EDUMFADebug("Starting poll thread...");
	bool success = false;
	this_thread::sleep_for(chrono::milliseconds(300));
	int maxIterations = POLL_THREAD_TIMEOUT_SECONDS * 1000 / POLL_THREAD_SLEEP_MILLISECONDS;
	while (_runPoll.load() && maxIterations)
	{
		if (PollTransaction(transactionId))
		{
			success = true;
			_runPoll.store(false);
			break;
		}
		this_thread::sleep_for(chrono::milliseconds(POLL_THREAD_SLEEP_MILLISECONDS));
		maxIterations--;
	}
	EDUMFADebug("Polling stopped" + string((maxIterations == 0 ? " because of timeout" : "")));
	// Only finalize if there was success while polling. If the authentication finishes otherwise, the polling is stopped without finalizing.
	if (success)
	{
		EDUMFADebug("Finalizing transaction...");
		EduMFAResponse pir;
		HRESULT hr = ValidateCheck(username, domain, L"", pir, transactionId, upn);
		if (FAILED(hr))
		{
			EDUMFADebug("/validate/check failed with " + to_string(hr));
		}
		callback(pir);
	}
}
catch (const std::exception& e)
{
	LogException(__FUNCTION__, e.what());
	_runPoll.store(false);
}
catch (...)
{
	LogException(__FUNCTION__, nullptr);
	_runPoll.store(false);
}

EduMFA::~EduMFA()
{
	StopPoll();
}

HRESULT EduMFA::ValidateCheck(
	const std::wstring& username,
	const std::wstring& domain,
	const std::wstring& otp,
	EduMFAResponse& responseObj,
	const std::string& transactionId,
	const std::wstring& upn,
	const std::map<std::string, std::string>& headers)
{
	EDUMFADebug(__FUNCTION__);
	map<string, string> parameters = {
		{ "pass", Convert::ToString(otp) },
	};
	if (!transactionId.empty())
	{
		parameters.try_emplace("transaction_id", transactionId);
	}
	return SendValidateCheck(username, domain, upn, std::move(parameters), headers, responseObj);
}

HRESULT EduMFA::SendValidateCheck(
	const std::wstring& username,
	const std::wstring& domain,
	const std::wstring& upn,
	std::map<std::string, std::string> parameters,
	const std::map<std::string, std::string>& headers,
	EduMFAResponse& responseObj)
{
	// Username+Domain/Realm or just UPN
	if (_config.sendUPN && !upn.empty())
	{
		string strUPN = Convert::ToString(upn);
		EDUMFADebug("Sending UPN " + strUPN);
		parameters.try_emplace("user", strUPN);
	}
	else
	{
		parameters.try_emplace("user", Convert::ToString(username));
		AppendRealm(domain, parameters);
	}

	string response = SendRequestWithFallback(EDUMFA_ENDPOINT_VALIDATE_CHECK, parameters, headers, RequestMethod::POST);

	// If the response is empty, there was an error in the endpoint
	if (response.empty())
	{
		EDUMFADebug("Response was empty. Endpoint error: " + Convert::LongToHexString(_endpoint.GetLastErrorCode()));
		return _endpoint.GetLastErrorCode();
	}

	return EvaluateResponse(response, responseObj);
}

std::string EduMFA::SendRequestWithFallback(
	const std::string& endpoint,
	const std::map<std::string, std::string>& parameters,
	const std::map<std::string, std::string>& headers,
	RequestMethod method)
{
	std::string response = _endpoint.SendRequest(endpoint, parameters, headers, method);

	// Just check for hostname since path and port are optional
	if (response.empty() && !_config.fallbackHostname.empty() && _endpoint.hostname != _config.fallbackHostname)
	{
		EDUMFAError(
			L"Primary host failed to respond, switching to fallback host: " + _config.fallbackHostname
			+ L" for the rest of the authentication.");
		_endpoint.hostname = _config.fallbackHostname;
		_endpoint.path = _config.fallbackPath;
		_endpoint.port = _config.fallbackPort;
		response = _endpoint.SendRequest(endpoint, parameters, headers, method);
	}
	return response;
}

HRESULT EduMFA::ValidateCheckFIDO(
	const std::wstring& username,
	const std::wstring& domain,
	const FIDOSignResponse& signResponse,
	const std::string& origin,
	EduMFAResponse& responseObj,
	const std::string& transactionId,
	const std::wstring& upn)
{
	if (transactionId.empty())
	{
		EDUMFAError("Unable to send FIDOSignResponse without transactionId!");
		return EDUMFA_ERROR_WRONG_PARAMETER;
	}

	map<string, string> parameters = {
		{ "pass", "" },
		{ "transaction_id", transactionId },
		{ "credentialid", signResponse.credentialid },
		{ "clientdata", signResponse.clientdata },
		{ "signaturedata", signResponse.signaturedata },
		{ "authenticatordata", signResponse.authenticatordata },
	};
	if (!signResponse.userHandle.empty())
	{
		parameters.try_emplace("userhandle", signResponse.userHandle);
	}

	return SendValidateCheck(username, domain, upn, std::move(parameters), { { "Origin", origin } }, responseObj);
}

/*!

@return EDUMFA_OFFLINE_NO_OFFLINE_DATA, EDUMFA_OFFLINE_DATA_NO_OTPS_LEFT, S_OK, E_FAIL
*/
HRESULT EduMFA::OfflineCheck(const std::wstring& username, const std::wstring& otp, __out std::string& serialUsed)
{
	EDUMFADebug(__FUNCTION__);
	string szUsername = Convert::ToString(username);

	HRESULT hr = offlineHandler.VerifyOfflineOTP(otp, szUsername, serialUsed);
	EDUMFADebug("Offline verification result: " + Convert::LongToHexString(hr));
	return hr;
}

HRESULT EduMFA::OfflineRefill(const std::wstring& username, const std::wstring& lastOTP, const std::string& serial)
{
	EDUMFADebug(__FUNCTION__);
	string refilltoken;
	string szUsername = Convert::ToString(username);
	string szLastOTP = Convert::ToString(lastOTP);

	HRESULT hr = offlineHandler.GetRefillToken(szUsername, serial, refilltoken);
	if (hr != S_OK)
	{
		EDUMFADebug("Failed to get parameters for offline refill!");
		return E_FAIL;
	}

	map<string, string> parameters = {
		{ "pass", szLastOTP },
		{ "refilltoken", refilltoken },
		{ "serial", serial },
	};

	string response =
		SendRequestWithFallback(EDUMFA_ENDPOINT_OFFLINE_REFILL, parameters, map<string, string>(), RequestMethod::POST);

	if (response.empty())
	{
		EDUMFADebug("Offline refill response was empty");
		return _endpoint.GetLastErrorCode();
	}

	OfflineData data;
	hr = _parser.ParseRefillResponse(response, szUsername, data);
	if (hr == S_OK)
	{
		// Add the serial of the token used to be able to identify it when adding new data
		data.serial = serial;
		offlineHandler.AddOfflineData(data);
	}
	else
	{
		// A failed parse (e.g. the server rejected the refill - wrong/expired refilltoken)
		// leaves data.username empty. Adding it anyway would create a dead, empty-OTP
		// entry for this serial that AddOfflineData can never match again (it keys on
		// username+serial), cluttering offlineFile.json for no benefit.
		EDUMFADebug("Offline refill failed, not adding data: " + Convert::LongToHexString(hr));
	}
	return hr;
}

bool EduMFA::StopPoll()
{
	EDUMFADebug("Stopping poll thread...");
	_runPoll.store(false);
	if (_workerThread.joinable())
	{
		_workerThread.join();
	}
	return true;
}

void EduMFA::PollTransactionAsync(
	std::wstring username,
	std::wstring domain,
	std::wstring upn,
	std::string transactionId,
	std::function<void(const EduMFAResponse&)> callback)
{
	StopPoll();
	_runPoll.store(true);
	_workerThread = std::thread(&EduMFA::PollThread, this, username, domain, upn, transactionId, callback);
}

bool EduMFA::PollTransaction(std::string transactionId)
{
	map<string, string> parameters = {
		{ "transaction_id", transactionId },
	};

	string response =
		SendRequestWithFallback(EDUMFA_ENDPOINT_POLLTRANSACTION, parameters, map<string, string>(), RequestMethod::GET);
	EDUMFADebug("Polltransaction response: " + response);
	return _parser.ParsePollTransaction(response);
}

bool EduMFA::CancelEnrollmentViaMultichallenge(std::string transactionId)
{
	map<string, string> parameters = {
		{ "transaction_id", transactionId },
		{ "cancel_enrollment", "true" },
	};
	string response =
		SendRequestWithFallback(EDUMFA_ENDPOINT_VALIDATE_CHECK, parameters, map<string, string>(), RequestMethod::POST);
	EDUMFADebug("Cancel enrollment response: " + response);
	EduMFAResponse pir;
	HRESULT hr = _parser.ParseResponse(response, pir);
	if (SUCCEEDED(hr))
	{
		return pir.isAuthenticationSuccessful();
	}
	return false;
}
