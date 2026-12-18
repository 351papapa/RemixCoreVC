#pragma once

#include <windows.h>
#include <remix/remix_c.h>

// A snapshot can use the ordered config channel once the runtime confirms that
// it routes the key to the game-state store. Older runtimes require the usual
// acknowledged SetGameValue call.
class RemixQueuedFrameState {
public:
    remixapi_ErrorCode Send(const remixapi_Interface& api, const char* key, const char* value,
                            const char* versionKey = "__vc.queuedFrameState.version") {
        if (!api.SetGameValue)
            return REMIXAPI_ERROR_CODE_NOT_INITIALIZED;

        if (api.GetGameValue != m_query || api.SetConfigVariable != m_queue || api.SetGameValue != m_write) {
            m_query = api.GetGameValue;
            m_queue = api.SetConfigVariable;
            m_write = api.SetGameValue;
            m_capability = Capability::Unknown;
            m_retryAfter = 0;
        }

        if (m_query && m_queue && m_capability == Capability::Unknown) {
            const auto now = GetTickCount64();
            if (now >= m_retryAfter) {
                char version[8]{};
                uint32_t bytes = 0;
                const auto status = m_query(versionKey, version, sizeof(version), &bytes);
                if (status == REMIXAPI_ERROR_CODE_SUCCESS) {
                    m_capability = bytes == 2 && version[0] == '1' && version[1] == '\0'
                        ? Capability::Supported : Capability::Unsupported;
                } else if (status == REMIXAPI_ERROR_CODE_INCOMPATIBLE_VERSION) {
                    m_capability = Capability::Unsupported;
                } else {
                    // Device startup can temporarily reject queries. Keep publishing via
                    // the acknowledged path while waiting to probe again.
                    m_retryAfter = now + 1000;
                }
            }
        }

        if (m_capability == Capability::Supported
            && m_queue(key, value) == REMIXAPI_ERROR_CODE_SUCCESS)
            return REMIXAPI_ERROR_CODE_SUCCESS;
        return m_write(key, value);
    }

private:
    enum class Capability { Unknown, Supported, Unsupported };
    PFN_remixapi_GetGameValue m_query = nullptr;
    PFN_remixapi_SetConfigVariable m_queue = nullptr;
    PFN_remixapi_SetGameValue m_write = nullptr;
    Capability m_capability = Capability::Unknown;
    ULONGLONG m_retryAfter = 0;
};
