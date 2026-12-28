#pragma once

#include <windows.h>
#include <string>

namespace Log
{
	// Directory may be empty, in which case messages only go to the debugger output.
	void Initialize(const std::wstring& directory);
	void Write(_Printf_format_string_ const wchar_t* format, ...);
	void WriteHr(const wchar_t* context, HRESULT hr);
}

// Human readable description of an HRESULT, including a hint for common device problems.
std::wstring HResultToMessage(HRESULT hr);

// HRESULT for GetLastError(), never returns a success code.
HRESULT LastErrorHr();

// Logs the failure and shows a modal error box.
void ReportError(HWND owner, const std::wstring& action, HRESULT hr);
