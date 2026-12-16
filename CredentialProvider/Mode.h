#pragma once

enum class Mode
{
	NO_CHANGE = 0,
	CHANGE_PASSWORD = 6,

	USERNAME = 10,
	PASSWORD = 11,
	USERNAMEPASSWORD = 12, // Required for send_pass.

	EDUMFA = 13,

	SEC_KEY_PIN = 21,
	SEC_KEY_NO_PIN = 22,    // Requires reset with autoLogon to get to CCredential::Connect directly
	SEC_KEY_NO_DEVICE = 23, // Requires reset with autoLogon to get to CCredential::Connect directly
};

template <typename... Modes> constexpr bool IsModeOneOf(Mode mode, Modes... modes) noexcept
{
	return ((mode == modes) || ...);
}

constexpr bool IsSecKeyMode(Mode mode) noexcept
{
	return IsModeOneOf(mode, Mode::SEC_KEY_PIN, Mode::SEC_KEY_NO_PIN, Mode::SEC_KEY_NO_DEVICE);
}
