#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <initializer_list>

#include "game_vc/CVehicle.h"
#include "game_vc/CAutomobile.h"
#include "game_vc/CTimer.h"
#include "game_vc/CDamageManager.h"
#include "game_vc/CWeather.h"
#include "game_vc/enums/eWeather.h"
#include <CClock.h>

/**
 * @file vehicle_flags_view.h
 * @brief �ṩ����״̬��ѯ�����ṹ/�������������ж��߼�
 */

 /**
  * @struct VehicleFlagsView
  * @brief ���ڼ򻯲�ѯ��������״̬���ƹ⡢���桢��ɲ��
  */
struct VehicleFlagsView {
    bool LightsOn;       ///< �����ƹ��Ƿ���
    bool EngineOn;       ///< �����Ƿ�����
    bool HandbrakeOn;    ///< ��ɲ�Ƿ�����
    VehicleFlagsView(bool lightsOn, bool engineOn, bool handbrakeOn)
        : LightsOn(lightsOn), EngineOn(engineOn), HandbrakeOn(handbrakeOn) {
    }
};

/**
 * @brief ��ȡ������ǰ�����ؼ�״̬���ơ�����������ɲ��
 */
inline VehicleFlagsView GetVehicleFlagsView(CVehicle& v) {
    return VehicleFlagsView(
        v.bLightsOn != 0,
        v.bEngineOn != 0,
        v.bIsHandbrakeOn != 0
    );
}

/**
 * @brief �ж�ǰ����Ƿ�Ӧ����
 */
inline bool ShouldFrontLightsBeOn(const CVehicle& v) {
    return v.bEngineOn && v.bLightsOn;
}

/**
 * @brief �ж�ɲ�����Ƿ�Ӧ����
 */
inline bool ShouldBrakeLightsBeOn(const CVehicle& v) {
    return v.m_pDriver && ((v.m_fBreakPedal > 0.05f) || v.bIsHandbrakeOn != 0);
}

/**
 * @brief �ж��������Ƿ�Ӧ����
 */
inline bool ShouldReversingLightsBeOn(const CVehicle& v) {
    return v.m_pDriver && (v.m_fGasPedal < -0.05f);
}

/**
 * @enum VehicleComponentState
 * @brief ����״̬ö��
 */
enum class VehicleComponentState {
    Ok,        ///< ���
    Damaged,   ///< ��
    Detached   ///< ����/��ʧ
};

/**
 * @namespace vehflags
 * @brief ����չ��������������ؿ������߼�
 */
namespace vehflags {
    /**
 * @brief �жϳ����Ƿ�ը(����Ϊ��)
 */
    inline bool IsVehicleBlownUp(const CVehicle* v) { return v && v->m_fHealth <= 0.0f; }

    /**
     * @brief �жϵ�ǰʱ���Ƿ�Ϊҹ�䣨Ӱ�쳵�Ƶƣ�
     */
    inline bool IsCarplateLitTime() { return CClock::GetIsTimeInRange(21, 7); }

    /**
     * @brief �жϵ�ǰ�����Ƿ�����
     */
    inline bool IsFoggyWeather() {
        return CWeather::NewWeatherType == WEATHER_FOGGY;
    }
    /**
     * @brief �ж��������Ƿ����ڼ����У�����չΪʵ��ʵ�֣�
     */
     /**
      * @brief 读取原版车辆报警计时字段
      *        m_nAlarmState @ offset 0x1A4 (int16)，语义同 reVC CVehicle::m_nAlarmState
      *        报警激活时非 0 且非 -1，每帧递出至 0
      */
    inline int16_t GetVehicleAlarmState(const CVehicle* v) {
        if (!v) return 0;
        return *reinterpret_cast<const int16_t*>(
            reinterpret_cast<const uint8_t*>(v) + 0x1A4);
    }

    /**
     * @brief 判断原版车辆报警是否激活（m_nAlarmState != 0 && != -1）
     */
    inline bool IsVehicleAlarmActive(const CVehicle& v) {
        int16_t s = GetVehicleAlarmState(&v);
        return s != 0 && s != -1 && !IsVehicleBlownUp(&v);
    }
    /**
     * @brief 安全判断车辆是否应使用灯光系统（automobile/bike，排除 heli/boat/plane）
     * GetVehicleAppearance(): 1=automobile, 2=bike, 3=heli, 4=boat, 5=plane
     */
    inline bool VehicleUsesLightSystemSafe(CVehicle* v) {
        if (!v) return false;
        if (!v->m_pHandlingData) return false;
        if (!v->m_pRwClump) return false;
        // ★ 用 m_nVehicleClass 简单字段, 不调虚函数 GetVehicleAppearance(),
        //   避免对半初始化车辆(vtable 未就绪)调用虚函数导致崩溃
        return v->m_nVehicleClass == VEHICLE_AUTOMOBILE
            || v->m_nVehicleClass == VEHICLE_BIKE;
    }
    inline bool VehicleUsesLightSystem(CVehicle* v) {
        return VehicleUsesLightSystemSafe(v);
    }
    inline bool IsBikeLightVehicleSafe(CVehicle* v) {
        if (!v) return false;
        return VehicleUsesLightSystemSafe(v) && v->m_nVehicleClass == VEHICLE_BIKE;
    }
    /**
     * @brief ������˸�ż�(ÿ500msһ��)
     */
    inline bool AlarmBlinkGateOn() {
        const uint32_t t = static_cast<uint32_t>(CTimer::m_snTimeInMilliseconds);
        return (t % 500u) < 250u;
    }
}



/**
 * @brief ��ѯĳ������ʵ����/����״̬
 * @param v  ��������
 * @param partFrame  ��Ҫ���Ĳ���frame
 * @return ��ӦVehicleComponentState
 */
inline VehicleComponentState GetComponentDamageState(const CVehicle& v, RwFrame* partFrame) {
    if (!partFrame) return VehicleComponentState::Ok;
    if (!vehflags::VehicleUsesLightSystemSafe(const_cast<CVehicle*>(&v))) return VehicleComponentState::Ok;

    CVehicle* veh = const_cast<CVehicle*>(&v);
    if (v.m_nVehicleClass != VEHICLE_AUTOMOBILE) return VehicleComponentState::Ok;

    CAutomobile* a = reinterpret_cast<CAutomobile*>(const_cast<CVehicle*>(&v));
    CDamageManager& dmg = a->m_carDamage;

    const char* nm = GetFrameNodeName(partFrame);
    if (!nm) return VehicleComponentState::Ok;

    // Damage ownership accepts both retained mesh frames and native dummy frames.
    std::string componentName(nm);
    for (const char* suffix : {"_ok", "_dam"}) {
        const auto len = std::strlen(suffix);
        if (componentName.size() >= len && componentName.compare(componentName.size()-len,len,suffix)==0) {
            componentName.resize(componentName.size()-len); break;
        }
    }
    if (componentName.size() >= 3 && componentName.compare(componentName.size()-3,3,"_hi")==0)
        componentName.resize(componentName.size()-3);
    if (componentName.size()<6 || componentName.compare(componentName.size()-6,6,"_dummy")!=0)
        componentName += "_dummy";
    nm=componentName.c_str();
    eDamageState state = DAMSTATE_OK;
    // panel��door��״̬�жϣ����ڵ����������ֶ�ƥ�䣩
    if (_stricmp(nm, "wing_lf_dummy") == 0)        state = (eDamageState)dmg.GetPanelStatus(WING_FRONT_LEFT);
    else if (_stricmp(nm, "wing_rf_dummy") == 0)    state = (eDamageState)dmg.GetPanelStatus(WING_FRONT_RIGHT);
    else if (_stricmp(nm, "wing_lr_dummy") == 0)    state = (eDamageState)dmg.GetPanelStatus(WING_REAR_LEFT);
    else if (_stricmp(nm, "wing_rr_dummy") == 0)    state = (eDamageState)dmg.GetPanelStatus(WING_REAR_RIGHT);
    else if (_stricmp(nm, "windscreen_dummy") == 0) state = (eDamageState)dmg.GetPanelStatus(WINDSCREEN);
    else if (_stricmp(nm, "bump_front_dummy") == 0) state = (eDamageState)dmg.GetPanelStatus(BUMP_FRONT);
    else if (_stricmp(nm, "bump_rear_dummy") == 0)  state = (eDamageState)dmg.GetPanelStatus(BUMP_REAR);

    else if (_stricmp(nm, "bonnet_dummy") == 0)     state = (eDamageState)dmg.GetDoorStatus(BONNET);
    else if (_stricmp(nm, "boot_dummy") == 0)       state = (eDamageState)dmg.GetDoorStatus(BOOT);
    else if (_stricmp(nm, "door_lf_dummy") == 0)    state = (eDamageState)dmg.GetDoorStatus(DOOR_FRONT_LEFT);
    else if (_stricmp(nm, "door_rf_dummy") == 0)    state = (eDamageState)dmg.GetDoorStatus(DOOR_FRONT_RIGHT);
    else if (_stricmp(nm, "door_lr_dummy") == 0)    state = (eDamageState)dmg.GetDoorStatus(DOOR_REAR_LEFT);
    else if (_stricmp(nm, "door_rr_dummy") == 0)    state = (eDamageState)dmg.GetDoorStatus(DOOR_REAR_RIGHT);
    else
        return VehicleComponentState::Ok;

    switch (state) {
    case DAMSTATE_OK:
        return VehicleComponentState::Ok;
    case DAMSTATE_DAMAGED:
    case DAMSTATE_OPENED_DAMAGED:
        return VehicleComponentState::Damaged;
    case DAMSTATE_NOTPRESENT:
        return VehicleComponentState::Detached;
    default:
        return VehicleComponentState::Ok;
    }
}
