#include "Utilities.h"
#include "helpers.h"
#include "scenario.h"
#include "guid.h"
#include "EduMFA.h"
#include "Convert.h"
#include "Translator.h"
#include <stdexcept>
#include <Shlwapi.h>
#include <SecureString.h>

using namespace std;

Utilities::Utilities(std::shared_ptr<Configuration> c) noexcept
{
	_config = c;
}

HRESULT Utilities::KerberosLogon(
	__out CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE*& pcpgsr,
	__out CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*& pcpcs,
	__in CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus,
	__in std::wstring username,
	__in std::wstring password,
	__in std::wstring domain)
{
	EDUMFADebug(string(__FUNCTION__) + " - Packing Credential with: ");

	HRESULT hr = S_OK;

	if (domain.empty())
	{
		EDUMFADebug("Domain is empty, getting ComputerName");
		domain = Utilities::ComputerName();
	}

	EDUMFADebug(L"Username: " + username);
	EDUMFADebug(
		L"Password: "
		+ (password.empty() ? L"empty password"
							: (_config->piconfig.logPasswords ? password : L"hidden but has value")));
	EDUMFADebug(L"Domain: " + domain);

	if (!domain.empty())
	{
		PWSTR pwzProtectedPassword;

		hr = ProtectIfNecessaryAndCopyPassword(password.c_str(), cpus, &pwzProtectedPassword);

		if (SUCCEEDED(hr))
		{
			KERB_INTERACTIVE_UNLOCK_LOGON kiul;
			SecureWString secureDomain(domain);
			SecureWString secureUsername(username);

			// Initialize kiul with weak references to our credential.
			hr = KerbInteractiveUnlockLogonInit(
				secureDomain.get(), secureUsername.get(), pwzProtectedPassword, cpus, &kiul);

			if (SUCCEEDED(hr))
			{
				// We use KERB_INTERACTIVE_UNLOCK_LOGON in both unlock and logon scenarios.
				hr = KerbInteractiveUnlockLogonPack(kiul, &pcpcs->rgbSerialization, &pcpcs->cbSerialization);

				if (SUCCEEDED(hr))
				{
					ULONG ulAuthPackage;
					hr = RetrieveNegotiateAuthPackage(&ulAuthPackage);

					if (SUCCEEDED(hr))
					{
						pcpcs->ulAuthenticationPackage = ulAuthPackage;
						pcpcs->clsidCredentialProvider = CLSID_CSample;
						*pcpgsr = CPGSR_RETURN_CREDENTIAL_FINISHED;
					}
				}
			}

			CoTaskMemFree(pwzProtectedPassword);
		}
	}
	else
	{
		hr = HRESULT_FROM_WIN32(GetLastError());
	}

	return hr;
}

HRESULT Utilities::KerberosChangePassword(
	__out CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* pcpgsr,
	__out CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* pcpcs,
	__in std::wstring username,
	__in std::wstring passwordOld,
	__in std::wstring passwordNew,
	__in std::wstring domain)
{
	EDUMFADebug(__FUNCTION__);
	KERB_CHANGEPASSWORD_REQUEST kcpr;
	ZeroMemory(&kcpr, sizeof(kcpr));

	HRESULT hr = S_OK;

	// Domain is user-controlled, so keep it in a wstring instead of a fixed buffer
	wstring domainName = domain;
	BOOL bGetCompName = true;

	if (domainName.empty())
	{
		WCHAR wsz[MAX_COMPUTERNAME_LENGTH + 1];
		DWORD cch = ARRAYSIZE(wsz);
		bGetCompName = GetComputerNameW(wsz, &cch);
		if (bGetCompName)
		{
			domainName = wsz;
		}
	}

	EDUMFADebug(L"User: " + username);
	EDUMFADebug(L"Domain: " + domainName);
	EDUMFADebug(
		L"Pw old: "
		+ (_config->piconfig.logPasswords ? passwordOld
										  : (passwordOld.empty() ? L"no value" : L"hidden but has value")));
	EDUMFADebug(
		L"Pw new: "
		+ (_config->piconfig.logPasswords ? passwordNew
										  : (passwordNew.empty() ? L"no value" : L"hidden but has value")));

	if (!domain.empty() || bGetCompName)
	{
		hr = UnicodeStringInitWithString(&domainName[0], &kcpr.DomainName);
		if (SUCCEEDED(hr))
		{
			SecureWString secureUsername(username);
			SecureWString secureOldPw(passwordOld);
			SecureWString secureNewPw(passwordNew);

			hr = UnicodeStringInitWithString(secureUsername.get(), &kcpr.AccountName);
			if (SUCCEEDED(hr)) hr = UnicodeStringInitWithString(secureOldPw.get(), &kcpr.OldPassword);
			if (SUCCEEDED(hr)) hr = UnicodeStringInitWithString(secureNewPw.get(), &kcpr.NewPassword);

			if (SUCCEEDED(hr))
			{
				kcpr.MessageType = KerbChangePasswordMessage;
				kcpr.Impersonating = FALSE;
				hr = KerbChangePasswordPack(kcpr, &pcpcs->rgbSerialization, &pcpcs->cbSerialization);
				if (SUCCEEDED(hr))
				{
					ULONG ulAuthPackage;
					hr = RetrieveNegotiateAuthPackage(&ulAuthPackage);
					if (SUCCEEDED(hr))
					{
						pcpcs->ulAuthenticationPackage = ulAuthPackage;
						pcpcs->clsidCredentialProvider = CLSID_CSample;
						*pcpgsr = CPGSR_RETURN_CREDENTIAL_FINISHED;
					}
				}
			}
		}
	}
	else
	{
		hr = HRESULT_FROM_WIN32(GetLastError());
	}

	return hr;
}

HRESULT Utilities::CredPackAuthentication(
	__out CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE*& pcpgsr,
	__out CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*& pcpcs,
	__in CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus,
	__in std::wstring username,
	__in std::wstring password,
	__in std::wstring domain)
{

	EDUMFADebug(__FUNCTION__);

	const DWORD credPackFlags = _config->provider.credPackFlags;
	PWSTR pwzProtectedPassword;
	HRESULT hr = ProtectIfNecessaryAndCopyPassword(password.c_str(), cpus, &pwzProtectedPassword);

	WCHAR wsz[MAX_SIZE_DOMAIN];
	DWORD cch = ARRAYSIZE(wsz);
	BOOL bGetCompName = false;

	if (domain.empty())
	{
		EDUMFADebug("Domain is empty, getting ComputerName");
		bGetCompName = GetComputerNameW(wsz, &cch);
	}
	if (bGetCompName)
	{
		domain = std::wstring(wsz);
	}

	if (SUCCEEDED(hr))
	{
		PWSTR domainUsername = NULL;
		hr = DomainUsernameStringAlloc(domain.c_str(), username.c_str(), &domainUsername);

		if (SUCCEEDED(hr))
		{
			EDUMFADebug(L"User and Domain:" + wstring(domainUsername));
			EDUMFADebug(L"Password:");
			if (_config->piconfig.logPasswords)
			{
				EDUMFADebug(password.c_str());
			}
			else
			{
				EDUMFADebug("Logging of passwords is disabled.");
			}
			DWORD size = 0;
			BYTE* rawbits = NULL;
			const DWORD packFlags = (CREDUIWIN_PACK_32_WOW & credPackFlags) ? CRED_PACK_WOW_BUFFER : 0;

			SecureWString securePassword(password);

			// First call only queries the required size
			if (CredPackAuthenticationBufferW(packFlags, domainUsername, securePassword.get(), NULL, &size))
			{
				hr = E_UNEXPECTED;
			}
			else
			{
				const DWORD dwErr = GetLastError();
				if (dwErr != ERROR_INSUFFICIENT_BUFFER)
				{
					hr = HRESULT_FROM_WIN32(dwErr);
				}
				else
				{
					// LogonUI frees rgbSerialization with CoTaskMemFree
					const DWORD cbAlloc = size;
					rawbits = static_cast<BYTE*>(CoTaskMemAlloc(cbAlloc));
					if (!rawbits)
					{
						hr = E_OUTOFMEMORY;
					}
					else if (!CredPackAuthenticationBufferW(
								 packFlags, domainUsername, securePassword.get(), rawbits, &size))
					{
						hr = HRESULT_FROM_WIN32(GetLastError());
						SecureZeroMemory(rawbits, cbAlloc);
						CoTaskMemFree(rawbits);
					}
					else
					{
						pcpcs->rgbSerialization = rawbits;
						pcpcs->cbSerialization = size;
					}
				}
			}

			HeapFree(GetProcessHeap(), 0, domainUsername);

			if (SUCCEEDED(hr))
			{
				ULONG ulAuthPackage;
				hr = RetrieveNegotiateAuthPackage(&ulAuthPackage);

				if (SUCCEEDED(hr))
				{
					pcpcs->ulAuthenticationPackage = ulAuthPackage;
					pcpcs->clsidCredentialProvider = CLSID_CSample;
					*pcpgsr = CPGSR_RETURN_CREDENTIAL_FINISHED;
				}
			}
		}

		CoTaskMemFree(pwzProtectedPassword);
	}

	return hr;
}

HRESULT Utilities::Clear(
	wchar_t* (&field_strings)[FID_NUM_FIELDS],
	CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR (&pcpfd)[FID_NUM_FIELDS],
	ICredentialProviderCredential* pcpc,
	ICredentialProviderCredentialEvents* pcpce,
	char clear)
{
	EDUMFADebug(__FUNCTION__);

	HRESULT hr = S_OK;

	for (unsigned int i = 0; i < FID_NUM_FIELDS && SUCCEEDED(hr); i++)
	{
		char do_something = 0;

		if ((pcpfd[i].cpft == CPFT_PASSWORD_TEXT && clear >= CLEAR_FIELDS_CRYPT)
			|| (pcpfd[i].cpft == CPFT_EDIT_TEXT && clear >= CLEAR_FIELDS_EDIT_AND_CRYPT))
		{
			if (field_strings[i])
			{
				// CoTaskMemFree (below) deals with NULL, but StringCchLength does not.
				const size_t len = lstrlen(field_strings[i]);
				SecureZeroMemory(field_strings[i], len * sizeof(*field_strings[i]));

				do_something = 1;
			}
		}

		if (do_something || clear >= CLEAR_FIELDS_ALL)
		{
			CoTaskMemFree(field_strings[i]);
			hr = SHStrDupW(L"", &field_strings[i]);

			if (pcpce)
			{
				pcpce->SetFieldString(pcpc, i, field_strings[i]);
			}
			if (clear == CLEAR_FIELDS_ALL_DESTROY)
			{
				CoTaskMemFree(pcpfd[i].pszLabel);
			}
		}
	}

	return hr;
}

HRESULT Utilities::SetFieldStatePairBatch(
	__in ICredentialProviderCredential* self,
	__in ICredentialProviderCredentialEvents* pCPCE,
	__in const FIELD_STATE_PAIR* pFSP)
{
	EDUMFADebug(__FUNCTION__);

	HRESULT hr = S_OK;

	if (!pCPCE || !self)
	{
		return E_INVALIDARG;
	}

	for (unsigned int i = 0; i < FID_NUM_FIELDS && SUCCEEDED(hr); i++)
	{
		hr = pCPCE->SetFieldState(self, i, pFSP[i].cpfs);

		if (SUCCEEDED(hr))
		{
			hr = pCPCE->SetFieldInteractiveState(self, i, pFSP[i].cpfis);
		}
	}

	return hr;
}

HRESULT Utilities::InitializeField(LPWSTR rgFieldStrings[FID_NUM_FIELDS], DWORD fieldIndex)
{
	HRESULT hr = E_INVALIDARG;
	const int hide_fullname = _config->hideFullName;
	const int hide_domainname = _config->hideDomainName;

	wstring loginText = EDUMFATranslate(TEXT_LOGIN_TEXT);
	wstring user_name = _config->credential.username;
	wstring domain_name = _config->credential.domain;
	wstring text;

	switch (fieldIndex)
	{
	case FID_NEW_PASS_1:
	case FID_NEW_PASS_2:
	case FID_OTP:
	case FID_SUBMIT_BUTTON: {
		hr = SHStrDupW(L"", &rgFieldStrings[fieldIndex]);
		break;
	}
	case FID_PASSWORD: {
		if (!_config->credential.password.empty())
		{
			hr = SHStrDupW(_config->credential.password.c_str(), &rgFieldStrings[fieldIndex]);
		}
		else
		{
			hr = SHStrDupW(L"", &rgFieldStrings[fieldIndex]);
		}
		break;
	}
	case FID_SUBTEXT: {
		if (_config->showDomainHint)
		{
			text = EDUMFATranslate(TEXT_DOMAIN_HINT) + _config->credential.domain;
		}
		hr = SHStrDupW(text.c_str(), &rgFieldStrings[fieldIndex]);
		break;
	}
	case FID_USERNAME: {
		hr = SHStrDupW((user_name.empty() ? L"" : user_name.c_str()), &rgFieldStrings[fieldIndex]);
		//EDUMFADebug(L"Setting username: " + wstring(rgFieldStrings[field_index]));
		break;
	}
	case FID_LARGE_TEXT: {
		// This is the USERNAME field which is displayed in the list of users to the right
		if (!loginText.empty())
		{
			hr = SHStrDupW(loginText.c_str(), &rgFieldStrings[fieldIndex]);
		}
		else
		{
			hr = SHStrDupW(L"eduMFA Login", &rgFieldStrings[fieldIndex]);
		}
		//EDUMFADebug(L"Setting large text: " + wstring(rgFieldStrings[fieldIndex]));
		break;
	}
	case FID_SMALL_TEXT: {
		// In CPUS_UNLOCK_WORKSTATION the username is already provided, therefore the field is disabled
		// and the name is displayed in this field instead (or hidden)
		if (_config->provider.cpu == CPUS_UNLOCK_WORKSTATION && !user_name.empty() && !hide_fullname
			&& !hide_domainname)
		{
			if (!domain_name.empty())
			{
				wstring fullName = user_name + L"@" + domain_name;

				hr = SHStrDupW(fullName.c_str(), &rgFieldStrings[fieldIndex]);
			}
			else if (!user_name.empty())
			{
				hr = SHStrDupW(user_name.c_str(), &rgFieldStrings[fieldIndex]);
			}
			else
			{
				hr = SHStrDupW(L"", &rgFieldStrings[fieldIndex]);
			}
		}
		else if (!user_name.empty() && hide_domainname && !hide_fullname)
		{
			hr = SHStrDupW(user_name.c_str(), &rgFieldStrings[fieldIndex]);
		}
		else
		{
			hr = SHStrDupW(L"", &rgFieldStrings[fieldIndex]);
		}
		//EDUMFADebug(L"Setting small text: " + wstring(rgFieldStrings[fieldIndex]));
		break;
	}
	/*case FID_LOGO:
	{
		hr = S_OK;
		break;
	}*/
	case FID_RESET_LINK: {
		hr = SHStrDupW(EDUMFATranslate(TEXT_RESET_LINK).c_str(), &rgFieldStrings[fieldIndex]);
		break;
	}
	case FID_FIDO_ONLINE: {
		hr = SHStrDupW(EDUMFATranslate(TEXT_USE_ONLINE_FIDO).c_str(), &rgFieldStrings[fieldIndex]);
		break;
	}
	default: {
		hr = SHStrDupW(L"", &rgFieldStrings[fieldIndex]);
		break;
	}
	}
	return hr;
}

HRESULT Utilities::CopyInputFields()
{
	EDUMFADebug(__FUNCTION__);
	switch (_config->provider.cpu)
	{
	case CPUS_LOGON:
	case CPUS_UNLOCK_WORKSTATION:
	case CPUS_CREDUI: {
		if (!_config->credential.passwordMustChange)
		{
			CopyUsernameField();
			CopyPasswordField();
			CopyOTPField();
			CopyWANPinField();
		}
		else
		{
			CopyPasswordChangeFields();
		}
		break;
	}
	}

	return S_OK;
}

HRESULT Utilities::CopyPasswordChangeFields()
{
	_config->credential.password = _config->provider.field_strings[FID_PASSWORD];
	_config->credential.newPassword1 = _config->provider.field_strings[FID_NEW_PASS_1];
	_config->credential.newPassword2 = _config->provider.field_strings[FID_NEW_PASS_2];
	if (_config->piconfig.logPasswords)
	{
		EDUMFADebug(L"Old pw: " + _config->credential.password);
		EDUMFADebug(L"new pw1: " + _config->credential.newPassword1);
		EDUMFADebug(L"New pw2: " + _config->credential.newPassword2);
	}
	return S_OK;
}

HRESULT Utilities::CopyUsernameField()
{
	wstring input;
	if (_config->provider.field_strings != nullptr)
	{
		input = wstring(_config->provider.field_strings[FID_USERNAME]);
	}

	EDUMFADebug(L"Copying user and domain from GUI: '" + input + L"'");
	wstring username, domain;

	Utilities::SplitUserAndDomain(input, username, domain);

	if (Utilities::CheckForUPN(input))
	{
		_config->credential.upn = input;
	}

	if (!username.empty())
	{
		wstring newUsername(username);
		EDUMFADebug(L"Changing user from '" + _config->credential.username + L"' to '" + newUsername + L"'");
		_config->credential.username = newUsername;
	}
	else
	{
		EDUMFADebug(L"Username is empty, keeping old value: '" + _config->credential.username + L"'");
	}

	if (!domain.empty())
	{
		EDUMFADebug(L"Changing domain from '" + _config->credential.domain + L"' to '" + domain + L"'");
		_config->credential.domain = domain;
	}
	else
	{
		EDUMFADebug(L"Domain is empty, keeping old value: '" + _config->credential.domain + L"'");
	}

	return S_OK;
}

HRESULT Utilities::CopyPasswordField()
{
	std::wstring newPassword(_config->provider.field_strings[FID_PASSWORD]);

	if (newPassword.empty())
	{
		EDUMFADebug("New password empty, keeping old value");
	}
	else
	{
		_config->credential.password = newPassword;

		EDUMFADebug(L"Copying password from GUI, value:");
		if (_config->piconfig.logPasswords)
		{
			EDUMFADebug(newPassword.c_str());
		}
		else
		{
			if (newPassword.empty())
			{
				EDUMFADebug("[Hidden] empty value");
			}
			else
			{
				EDUMFADebug("[Hidden] has value");
			}
		}
	}
	return S_OK;
}

HRESULT Utilities::CopyOTPField()
{
	wstring newOTP(_config->provider.field_strings[FID_OTP]);
	EDUMFADebug(L"Loading OTP from GUI, from '" + _config->credential.otp + L"' to '" + newOTP + L"'");
	_config->credential.otp = newOTP;

	return S_OK;
}

HRESULT Utilities::CopyWANPinField()
{
	std::wstring pin(_config->provider.field_strings[FID_FIDO_PIN]);
	if (pin.empty())
	{
		EDUMFADebug("New PIN empty, keeping old value");
	}
	else
	{
		EDUMFADebug(L"Copying PIN from GUI");
		_config->credential.fido2PIN = pin;
	}
	return S_OK;
}

std::wstring Utilities::ComputerName()
{
	wstring ret;
	WCHAR wsz[MAX_SIZE_DOMAIN];
	DWORD cch = ARRAYSIZE(wsz);

	const BOOL bGetCompName = GetComputerNameW(wsz, &cch);
	if (bGetCompName)
	{
		ret = wstring(wsz, cch);
	}
	else
	{
		EDUMFADebug("Failed to retrieve computer name: " + to_string(GetLastError()));
	}
	return ret;
}

void Utilities::SplitUserAndDomain(const std::wstring& input, std::wstring& username, std::wstring& domain)
{
	auto pos = input.find(L'\\');
	if (pos == std::string::npos)
	{
		pos = input.find('@');
		if (pos != std::string::npos)
		{
			username = input.substr(0, pos);
			domain = input.substr(pos + 1, input.length());
		}
		else
		{
			// only user input, copy string
			username = wstring(input);
		}
	}
	else
	{
		// Actually split DOMAIN\USER
		username = wstring(input.substr(pos + 1, input.size()));
		domain = wstring(input.substr(0, pos));
	}

	if (domain == L".")
	{
		domain = Utilities::ComputerName();
	}
}

bool Utilities::CheckForUPN(const std::wstring& input) noexcept
{
	return input.find(L"@") != string::npos && input.find(L"\\") == string::npos;
}
