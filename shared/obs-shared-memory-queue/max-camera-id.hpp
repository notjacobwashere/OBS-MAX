// OBS MAX virtual cameras have separate identities and queues from OBS Program.
#pragma once

#include <windows.h>
#include <objbase.h>
#include <string>

namespace MaxCameraId {
inline constexpr unsigned long Family = 0x8E26B17A;
inline constexpr unsigned short Version = 0x38A6;

inline bool belongsToMax(const GUID &id)
{
	return id.Data1 == Family && id.Data2 == Version;
}

inline std::wstring guidString(const GUID &id)
{
	wchar_t text[40]{};
	StringFromGUID2(id, text, ARRAYSIZE(text));
	return text;
}

inline std::wstring queueName(const GUID &id, DWORD generation = 0)
{
	auto result = L"Local\\OBSMax.Camera." + guidString(id);
	if (generation)
		result += L"." + std::to_wstring(generation);
	return result;
}
} // namespace MaxCameraId
