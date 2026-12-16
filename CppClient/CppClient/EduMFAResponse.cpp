/* * * * * * * * * * * * * * * * * * * * *
**
** Copyright 2025 NetKnights GmbH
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

#include "EduMFAResponse.h"
#include "Logger.h"
#include <algorithm>

bool EduMFAResponse::IsPushAvailable()
{
	for (auto& challenge : challenges)
	{
		if (challenge.type == "push" || challenge.type == "smartphone")
		{
			return true;
		}
	}
	return false;
}

bool EduMFAResponse::isAuthenticationSuccessful() const
{
	return authenticationStatus == AuthenticationStatus::ACCEPT
		   || (authenticationStatus == AuthenticationStatus::NOT_SET && challenges.empty() && value);
}

std::string EduMFAResponse::GetPushMessage()
{
	for (auto& challenge : challenges)
	{
		if (challenge.type == "push")
		{
			return challenge.message;
		}
	}
	return "";
}

std::string Concatenate(std::vector<std::string> vec)
{
	std::string msg;
	for (auto& m : vec)
	{
		msg += m + ", ";
	}
	// Remove the last comma and space
	if (!msg.empty())
	{
		msg.pop_back();
		msg.pop_back();
	}

	return msg;
}

std::string EduMFAResponse::GetNonFIDOMessage()
{
	if (challenges.empty())
	{
		return "";
	}
	std::vector<std::string> messages;
	for (auto& challenge : challenges)
	{
		if (std::find(messages.begin(), messages.end(), challenge.message) == messages.end()
			&& challenge.type != "webauthn")
		{
			messages.push_back(challenge.message);
		}
	}
	return Concatenate(messages);
}

bool EduMFAResponse::IsVersionHigherOrEqual(int major, int minor, int patch) const
{
	if (eduMFAVersionMajor > major)
	{
		return true;
	}
	else if (eduMFAVersionMajor == major)
	{
		if (eduMFAVersionMinor > minor)
		{
			return true;
		}
		else if (eduMFAVersionMinor == minor)
		{
			return eduMFAVersionPatch >= patch;
		}
	}
	return false;
}
