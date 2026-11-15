#include "NumosWorldChange.h"

#include "CGame.h"
#include "GameLogPath.h"
#include "ModuleLogSwitch.h"
#include "plugin.h"

#include <bridge_remix_api.h>
#include <remix_c.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <windows.h>

namespace numos_world {
namespace {

constexpr const char* kWorldChangeKey = "rtx.skyProvider.worldChangeCount";

remixapi_Interface s_remixInterface = {};
bool s_remixInitialized = false;
bool s_remixInitAttempted = false;
bool s_remixApiUnavailable = false;

bool s_worldChangePending = false;
const char* s_worldChangeReason = "world change";
uint32_t s_worldChangeValue = 0;
unsigned s_restartCount = 0;
FILE* s_logFile = nullptr;

bool s_currAreaKnown = false;
int s_lastCurrArea = 0;

void Log(const char* format, ...) {
    char message[384];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(message, sizeof(message), _TRUNCATE, format, args);
    va_end(args);

    if (!s_logFile) {
        s_logFile = modulelog::open<modulelog::Environment>("RemixCoreVC_NumosWorld.log", "w");
    }
    if (s_logFile) {
        const ULONGLONG now = GetTickCount64();
        std::fprintf(s_logFile, "[%llu] %s\n",
            static_cast<unsigned long long>(now), message);
        std::fflush(s_logFile);
    }
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

void DisableRemixApi(remixapi_ErrorCode status) {
    if (status != REMIXAPI_ERROR_CODE_NOT_INITIALIZED) {
        return;
    }
    s_remixApiUnavailable = true;
    s_remixInitialized = false;
    std::memset(&s_remixInterface, 0, sizeof(s_remixInterface));
}

void InitRemixApi() {
    if (s_remixInitialized || s_remixInitAttempted || s_remixApiUnavailable) {
        return;
    }
    if (!GetModuleHandleA("d3d9.dll")) {
        return;
    }

    s_remixInitAttempted = true;
    const remixapi_ErrorCode status = remixapi::bridge_initRemixApi(&s_remixInterface);
    if (status != REMIXAPI_ERROR_CODE_SUCCESS) {
        if (status != REMIXAPI_ERROR_CODE_NOT_INITIALIZED) {
            s_remixApiUnavailable = true;
        }
        return;
    }
    s_remixInitialized = true;
}

void RequestWorldChange(const char* reason) {
    s_worldChangePending = true;
    s_worldChangeReason = reason != nullptr ? reason : "world change";
}

void PollCurrArea() {
    const int currArea = CGame::currArea;
    if (!s_currAreaKnown) {
        s_currAreaKnown = true;
        s_lastCurrArea = currArea;
        return;
    }
    if (currArea == s_lastCurrArea) {
        return;
    }

    s_lastCurrArea = currArea;
    RequestWorldChange("CGame::currArea changed");
}

void FlushWorldChange() {
    if (!s_worldChangePending || !s_remixInitialized ||
        !s_remixInterface.SetConfigVariable) {
        return;
    }

    uint32_t nextValue = s_worldChangeValue + 1u;
    if (nextValue == 0u) {
        nextValue = 1u;
    }

    char value[16];
    _snprintf_s(value, sizeof(value), _TRUNCATE, "%u", nextValue);
    const remixapi_ErrorCode status =
        s_remixInterface.SetConfigVariable(kWorldChangeKey, value);

    Log("%s reason=%s value=%u status=%d",
        status == REMIXAPI_ERROR_CODE_SUCCESS ? "sent" : "failed",
        s_worldChangeReason, nextValue, static_cast<int>(status));

    if (status == REMIXAPI_ERROR_CODE_SUCCESS) {
        s_worldChangeValue = nextValue;
        s_worldChangePending = false;
        return;
    }

    DisableRemixApi(status);
    // The request belongs to one world transition. If this runtime does not
    // accept the key, do not retry it on every rendered frame.
    s_worldChangePending = false;
}

} // namespace

void install() {
    static bool installed = false;
    if (installed) {
        return;
    }
    installed = true;
    Log("installed key=%s", kWorldChangeKey);

    // restartGameEvent is emitted before GenericLoad rebuilds the world. Publish
    // the world change immediately so NUMOS discards measurements from the old
    // save before the new scene is rendered. Waiting for m_bGameNotLoaded here
    // delayed the signal by several visible frames and produced a black sky.
    plugin::Events::restartGameEvent += [] {
        s_currAreaKnown = false;
        ++s_restartCount;
        RequestWorldChange("game restart/save load");
        Log("queued restart=%u before world rebuild", s_restartCount);
    };

    plugin::Events::drawingEvent.before += [] {
        InitRemixApi();
        PollCurrArea();
        FlushWorldChange();
    };
}

} // namespace numos_world
