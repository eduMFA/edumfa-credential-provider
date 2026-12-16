#pragma once
#include <string>
#include <vector>

struct FIDOSignRequest
{
	std::vector<std::string> allowCredentialIds; // base64url
	std::string challenge;                       // base64url
	std::string rpId;
	std::string userVerification;
};
