#pragma once

#include <windows.h>
#include <objidl.h>

#include <string>
#include <vector>

namespace pellic {

HRESULT CreateFileDropDataObject(
    const std::vector<std::wstring>& filePaths,
    IDataObject** outDataObject);

HRESULT StartFileDragDrop(
    const std::vector<std::wstring>& filePaths,
    DWORD* outEffect = nullptr);

}  // namespace pellic
