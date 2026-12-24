#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <rtcapi.h>
#include <cstdlib>
#include <new>
#include <new.h>

namespace TFE_Mingw
{
    inline _PNH s_allocationHandler = nullptr;

    inline void allocationFailed()
    {
        if (!s_allocationHandler || !s_allocationHandler(0))
            throw std::bad_alloc();
    }

    inline void setAllocationHandler(_PNH handler)
    {
        s_allocationHandler = handler;
        std::set_new_handler(handler ? allocationFailed : nullptr);
    }
}

#define _set_new_handler(handler) TFE_Mingw::setAllocationHandler(handler)
// MinGW's MSVCRT build uses the default abort reporting behavior.
#define _set_abort_behavior(flags, mask) ((void)0)
#define _AddressOfReturnAddress __builtin_frame_address
#define _ReturnAddress() __builtin_return_address(0)
