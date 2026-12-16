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
#include "Convert.h"
#include "FIDODevice.h"
#include "Logger.h"
#include <memory>
#include <sstream>

constexpr size_t maxDevices = 64;

struct FidoDevDeleter
{
	void operator()(fido_dev_t* dev) const
	{
		if (dev)
		{
			fido_dev_close(dev);
			fido_dev_free(&dev);
		}
	}
};
using unique_fido_dev_t = std::unique_ptr<fido_dev_t, FidoDevDeleter>;

struct FidoAssertDeleter
{
	void operator()(fido_assert_t* a) const
	{
		if (a) fido_assert_free(&a);
	}
};
using unique_fido_assert_t = std::unique_ptr<fido_assert_t, FidoAssertDeleter>;

struct FidoDevInfoDeleter
{
	void operator()(fido_dev_info_t* info) const
	{
		if (info)
		{
			fido_dev_info_free(&info, maxDevices);
		}
	}
};
using unique_fido_dev_info_t = std::unique_ptr<fido_dev_info_t, FidoDevInfoDeleter>;

namespace
{
static void FidoLogRedirect(const char* message)
{
	if (message)
	{
		std::string msg(message);
		// Remove trailing newline if present to avoid double spacing in logs
		if (!msg.empty() && msg.back() == '\n')
		{
			msg.pop_back();
		}
		EDUMFADebug("[libfido2] " + msg);
	}
}

static unique_fido_dev_t OpenFidoDevice(const std::string& devicePath, int& outError)
{
	outError = FIDO_OK;
	if (devicePath.empty())
	{
		EDUMFAError("No device path provided");
		outError = FIDO_ERR_INVALID_ARGUMENT;
		return nullptr;
	}

	unique_fido_dev_t dev(fido_dev_new());
	if (!dev)
	{
		EDUMFAError("fido_dev_new failed.");
		outError = FIDO_ERR_INTERNAL;
		return nullptr;
	}

	int res = fido_dev_open(dev.get(), devicePath.c_str());
	if (res != FIDO_OK)
	{
		EDUMFAError("fido_dev_open: " + std::string(fido_strerr(res)) + " code: " + std::to_string(res));
		outError = FIDO_ERR_INTERNAL;
		return nullptr;
	}

	return dev;
}

static int GetAssert(
	const FIDOSignRequest& signRequest,
	const std::string& origin,
	const std::string& pin,
	const std::string& devicePath,
	fido_assert_t* assert,
	std::vector<unsigned char>& clientDataOut)
{
	int res = FIDO_OK;
	auto dev = OpenFidoDevice(devicePath, res);
	if (!dev || res != FIDO_OK)
	{
		return res != FIDO_OK ? res : FIDO_ERR_INTERNAL;
	}

	for (auto& credentialId : signRequest.allowCredentialIds)
	{
		EDUMFADebug("Adding allow credential with id: " + credentialId);
		auto cred = Convert::Base64URLDecode(credentialId);
		res = fido_assert_allow_cred(assert, cred.data(), cred.size());
		if (res != FIDO_OK)
		{
			EDUMFADebug("fido_assert_allow_cred: " + std::string(fido_strerr(res)) + " code: " + std::to_string(res));
		}
	}

	// eduMFA compares the challenge as is
	std::string cData = "{\"type\": \"webauthn.get\", \"challenge\": \"" + signRequest.challenge + "\", \"origin\": \""
						+ origin + "\", \"crossOrigin\": false}";
	clientDataOut = std::vector<unsigned char>(cData.begin(), cData.end());
	res = fido_assert_set_clientdata(assert, clientDataOut.data(), clientDataOut.size());
	if (res != FIDO_OK)
	{
		EDUMFADebug("fido_assert_set_clientdata: " + std::string(fido_strerr(res)) + " code: " + std::to_string(res));
	}

	res = fido_assert_set_rp(assert, signRequest.rpId.c_str());
	if (res != FIDO_OK)
	{
		EDUMFADebug("fido_assert_set_rp: " + std::string(fido_strerr(res)) + " code: " + std::to_string(res));
	}

	// User verification
	bool hasUV = fido_dev_has_uv(dev.get());
	EDUMFADebug(
		"Device has user verification: " + std::to_string(hasUV) + " and request is: " + signRequest.userVerification);

	if (hasUV && signRequest.userVerification == "discouraged")
	{
		res = fido_assert_set_uv(assert, FIDO_OPT_FALSE);
		if (res != FIDO_OK)
		{
			EDUMFADebug("fido_assert_set_uv: " + std::string(fido_strerr(res)) + " code: " + std::to_string(res));
		}
		else
		{
			EDUMFADebug("User verification set to 'discouraged'");
		}
	}

	return fido_dev_get_assert(dev.get(), assert, pin.empty() ? NULL : pin.c_str());
}
} // namespace

std::optional<FIDODevice> FIDODevice::GetWinHello()
{
	fido_init(fidoFlags);
	size_t ndevs;
	int res = FIDO_OK;
	unique_fido_dev_info_t deviceList(fido_dev_info_new(maxDevices));

	if (!deviceList)
	{
		EDUMFAError("fido_dev_info_new returned NULL");
		return std::nullopt;
	}

	if ((res = fido_dev_info_manifest(deviceList.get(), maxDevices, &ndevs)) != FIDO_OK)
	{
		std::string fidoStrerr = fido_strerr(res);
		EDUMFAError("fido_dev_info_manifest: " + fidoStrerr + " " + std::to_string(res));
		return std::nullopt;
	}

	std::optional<FIDODevice> foundDevice = std::nullopt;

	for (size_t i = 0; i < ndevs; i++)
	{
		const fido_dev_info_t* di = fido_dev_info_ptr(deviceList.get(), i);
		FIDODevice dev(di, false);

		if (dev.IsWinHello())
		{
			foundDevice = dev;
			break;
		}
	}

	return foundDevice;
}

std::vector<FIDODevice> FIDODevice::GetDevices(bool filterWindowsHello, bool log)
{
	if (log)
	{
		EDUMFADebug("Searching for connected FIDO devices, filterWindowsHello=" + std::to_string(filterWindowsHello));
	}
	fido_init(fidoFlags);
	std::vector<FIDODevice> ret;
	size_t ndevs;
	int res = FIDO_OK;
	unique_fido_dev_info_t deviceList(fido_dev_info_new(maxDevices));

	if (!deviceList)
	{
		EDUMFAError("fido_dev_info_new returned NULL");
		return ret;
	}

	if ((res = fido_dev_info_manifest(deviceList.get(), maxDevices, &ndevs)) != FIDO_OK)
	{
		std::string fidoStrerr = fido_strerr(res);
		EDUMFAError("fido_dev_info_manifest: " + fidoStrerr + " " + std::to_string(res));
		return ret;
	}

	for (size_t i = 0; i < ndevs; i++)
	{
		const fido_dev_info_t* di = fido_dev_info_ptr(deviceList.get(), i);
		FIDODevice dev(di);

		if (dev.IsWinHello() && filterWindowsHello)
		{
			continue;
		}
		ret.push_back(dev);
	}

	if (log)
	{
		EDUMFADebug("Found " + std::to_string(ret.size()) + " FIDO device(s)");
	}

	return ret;
}

FIDODevice::FIDODevice(const fido_dev_info_t* devinfo, bool log)
{
	unique_fido_dev_t dev(fido_dev_new_with_info(devinfo));
	if (dev == NULL)
	{
		EDUMFAError("Unable to allocate for fido_dev_t");
		return;
	}

	int res = fido_dev_open_with_info(dev.get());
	if (res != FIDO_OK)
	{
		EDUMFAError("fido_dev_open_with_info: " + std::string(fido_strerr(res)) + " " + std::to_string(res));
	}
	else
	{
		_path = fido_dev_info_path(devinfo);
		_manufacturer = fido_dev_info_manufacturer_string(devinfo);
		_product = fido_dev_info_product_string(devinfo);
		_hasPin = fido_dev_has_pin(dev.get());
		_isWinHello = fido_dev_is_winhello(dev.get());
		ReadFirmwareVersion(dev.get());
		if (log)
			EDUMFADebug(
				"New FIDO device: " + ToString() + " hasPin: " + std::to_string(_hasPin)
				+ " isWinHello: " + std::to_string(_isWinHello));
	}
}

std::string FIDODevice::ToString() const
{
	return "[" + _manufacturer + "][" + _product + "][" + GetFirmwareVersionString() + "][" + _path + "]";
}

int FIDODevice::Sign(
	const FIDOSignRequest& signRequest,
	const std::string& origin,
	const std::string& pin,
	FIDOSignResponse& signResponse) const
{
	EDUMFADebug("FIDODevice::Sign with device " + this->ToString());
	if (libfidoDebug) fido_set_log_handler(FidoLogRedirect);

	unique_fido_assert_t assert(fido_assert_new());
	if (!assert)
	{
		EDUMFAError("fido_assert_new failed.");
		return FIDO_ERR_INTERNAL;
	}

	std::vector<unsigned char> clientData;
	int res = GetAssert(signRequest, origin, pin, _path, assert.get(), clientData);
	if (res != FIDO_OK)
	{
		EDUMFADebug("fido_dev_get_assert: " + std::string(fido_strerr(res)) + " code: " + std::to_string(res));
		return res;
	}

	// With an allow list, the authenticator returns exactly one assertion
	if (fido_assert_count(assert.get()) < 1)
	{
		EDUMFAError("Authenticator returned no assertion");
		return FIDO_ERR_NO_CREDENTIALS;
	}

	signResponse.clientdata = Convert::Base64URLEncode(clientData);
	signResponse.credentialid =
		Convert::Base64URLEncode(fido_assert_id_ptr(assert.get(), 0), fido_assert_id_len(assert.get(), 0));
	signResponse.authenticatordata = Convert::Base64URLEncode(
		fido_assert_authdata_raw_ptr(assert.get(), 0), fido_assert_authdata_raw_len(assert.get(), 0));
	signResponse.signaturedata =
		Convert::Base64URLEncode(fido_assert_sig_ptr(assert.get(), 0), fido_assert_sig_len(assert.get(), 0));
	// The user handle is the token serial as plain string
	auto pbUserHandle = fido_assert_user_id_ptr(assert.get(), 0);
	auto cbUserHandle = fido_assert_user_id_len(assert.get(), 0);
	signResponse.userHandle =
		pbUserHandle ? std::string(reinterpret_cast<const char*>(pbUserHandle), cbUserHandle) : std::string();

	return FIDO_OK;
}

std::string FIDODevice::GetFirmwareVersionString() const
{
	if (_firmwareVersion == 0) return "Unknown";

	// Try to parse firmware version as major.minor.patch
	unsigned int major = (_firmwareVersion >> 16) & 0xFF;
	unsigned int minor = (_firmwareVersion >> 8) & 0xFF;
	unsigned int patch = _firmwareVersion & 0xFF;

	std::stringstream ss;
	ss << std::dec << major << "." << minor << "." << patch;

	ss << " (Raw: 0x" << std::hex << _firmwareVersion << ")";

	return ss.str();
}

void FIDODevice::ReadFirmwareVersion(fido_dev_t* dev)
{
	fido_cbor_info_t* info = fido_cbor_info_new();
	if (info == NULL)
	{
		EDUMFAError("Unable to allocate memory for fido_cbor_info_t!");
		return;
	}
	// This call may block
	const int res = fido_dev_get_cbor_info(dev, info);
	if (res == FIDO_OK)
	{
		_firmwareVersion = fido_cbor_info_fwversion(info);
	}
	else
	{
		EDUMFAError("fido_dev_get_cbor_info: " + std::string(fido_strerr(res)) + " code: " + std::to_string(res));
	}
	fido_cbor_info_free(&info);
}
