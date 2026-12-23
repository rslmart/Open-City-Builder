// windows.h for the Windows build, included through this header only: lean (WIN32_LEAN_AND_MEAN, NOMINMAX), Winsock first,
// and without the A/W name macros that would rename the game's own methods (cIGZMessageServer::PostMessage became
// PostMessageA). Code that calls Win32 names the A or W function explicitly, and includes Windows headers only through this one.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
// every other Windows header the game uses, here, before the names below are undefined (they rely on them)
#include <shlobj.h>
#include <psapi.h>
#include <dbghelp.h>
#undef PostMessage
#undef SendMessage
#undef GetMessage
#undef PeekMessage
#undef DispatchMessage
#undef DrawText
#undef DrawState
#undef CreateWindow
#undef FindWindow
#undef RegisterClass
#undef GetClassName
#undef LoadImage
#undef LoadString
#undef LoadCursor
#undef LoadIcon
#undef GetObject
#undef CreateFont
#undef MessageBox
#undef DeleteFile
#undef CopyFile
#undef MoveFile
#undef CreateDirectory
#undef RemoveDirectory
#undef GetCurrentDirectory
#undef SetCurrentDirectory
#undef GetUserName
#undef GetComputerName
#undef GetCommandLine
#undef GetEnvironmentVariable
#undef SetEnvironmentVariable
#undef GetModuleFileName
#undef GetTempPath
#undef FindFirstFile
#undef FindNextFile
#undef GetFileAttributes
#undef CreateFile
#undef CreateEvent
#undef CreateMutex
#undef CreateSemaphore
#undef StartDoc
#undef GetTextMetrics
#undef OpenEvent
#undef far    // 16-bit Windows pointer qualifiers, still defined: the game has members named far / near (FAR and NEAR stay)
#undef near
