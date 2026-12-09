#pragma once

// Force-included for the library. windows.h defines SendMessage as a macro,
// which renames the A2A RPC and the generated gRPC method. Include Winsock
// before windows.h, then drop the macro so every translation unit sees the
// real method name.
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#  ifdef SendMessage
#    undef SendMessage
#  endif
#endif
