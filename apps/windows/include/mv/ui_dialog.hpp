#pragma once
#include <windows.h>
#include <string>
#include <string_view>
#include <vector>

namespace mv {
// Call on the owner's UI thread with the application modal guard set: these
// dialogs pump messages, including worker completions and external open requests.
bool confirmFiles(HWND owner,std::wstring_view title,const std::vector<std::wstring>& lines,std::wstring_view warning);
void showDetails(HWND owner,std::wstring_view title,const std::vector<std::wstring>& lines);
void showAbout(HWND owner,std::wstring_view version);
}
