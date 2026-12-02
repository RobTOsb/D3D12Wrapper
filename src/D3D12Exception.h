#pragma once

#include "pch.h"

// Logs why the device was removed and what DRED recorded (where each unfinished command list stopped, the page
// fault and the allocations at its address), once, if it was. In D3D12Device.cpp.
void ReportDeviceRemoval();

class D3D12Exception : public std::runtime_error
{
public:
    // A call that fails once the device is removed comes here first, so the removal is reported where it is noticed.
    D3D12Exception(const char* message, HRESULT hr) : std::runtime_error(Describe(message, hr)), hr_(hr) { ReportDeviceRemoval(); }

    HRESULT GetErrorCode() const noexcept
    {
        return hr_;
    }

private:
    static std::string Describe(const char* message, HRESULT hr)
    {
        char system[512] = {};
        const DWORD length = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                            nullptr,
                                            hr,
                                            MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                            system,
                                            sizeof(system),
                                            nullptr);
        std::string text = message ? message : "";
        std::string reason(system, length);
        while (!reason.empty() && static_cast<unsigned char>(reason.back()) <= ' ')
        {
            reason.pop_back();
        }
        char code[16];
        snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned>(hr));
        text += reason.empty() ? std::string(" (") + code + ")" : " " + reason + " (" + code + ")";
        return text;
    }

    HRESULT hr_;
};
