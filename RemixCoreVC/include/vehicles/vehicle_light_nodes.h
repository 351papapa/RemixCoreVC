#include "GameLogPath.h"
#pragma once
#include "mvl_vehicle_txd.h"
#include "vehicle_material_instances.h"
#include <string_view>
#include <string>
#include <array>
#include <iterator>
#include <cmath>
#include <vector>
#include <map>
#include <cctype>
#include <cstdio>

// ----------------------
// 警笛灯系统
// ----------------------
/// 警笛单步状态: 亮(on+颜色) / 灭(off)
struct SirenStepColor {
    bool  on{ false };
    CRGBA color{ 255, 255, 255, 255 };
};

/// 警笛节点与载具部件的绑定(子树里带部件后缀的帧, 如 _wrf/_bfront)
struct SirenPartBinding {
    RwFrame* part{ nullptr };
    bool hasOk{ false };     // 子树里有 _ok 变体
    bool hasDam{ false };    // 子树里有 _dam 变体
    bool hasPlain{ false };  // 只有部件后缀、无状态后缀
};

/// 单个警笛灯节点（对应一个 frame: siren_<组>_<[序号]_><颜色序列>）
struct SirenLightNode {
    RwFrame* frame{ nullptr };
    int startStep{ 1 };                  // 起始亮起步（1-based，省略序号=1）
    std::vector<SirenStepColor> steps;   // 每步的颜色/灭，步长=序列长度
    int lightId{ 0 };                    // RTX 球灯 id（收集时分配, 5300 起）
    bool isDash{ false }; // Dedicated siren_dash material-color light, without a user group.
    bool mirror{ false };                // siren2_ 前缀: 灯光镜像到对称侧
    RwFrame* mirrorFrame{ nullptr };     // 镜像灯光位置帧（收集时创建）
    bool isStatic{ false };              // siren_static_: 开警笛后常亮(不参与步骤时钟)
    std::vector<SirenPartBinding> bindings;  // 子树绑定到的载具部件
};

/// 一组警笛灯（组名是循环状态 key，互不干扰）
struct SirenLightGroup {
    std::vector<SirenLightNode> nodes;
    int cycleLength{ 0 };                // = max(startStep + steps.size() - 1)
    int stepMs{ 0 };                     // 组内每步时长(ms), 0=用全局默认(time_siren_<组>_<ms>)
};

// ----------------------
// ������������
// ----------------------
/// �ڵ�->����ê��ӳ��
struct BoundAnchor {
    RwFrame* light{ nullptr };
    RwFrame* part{ nullptr };
    bool     attached{ false };
};

/// ������״̬��
struct PartStateGroup {
    RwFrame* part{ nullptr };
    std::vector<RwFrame*> okGroup;
    std::vector<RwFrame*> damGroup;
};

/// �������ƹ����ݽṹ��ÿ������һ�ݣ�
struct VehicleMirrorBinding { RwFrame* source; RwFrame* target; RwMatrix local; };
struct TaxiLightNode {
    RwFrame* frame{};
    unsigned extra{};
    RpAtomic* sign{};
};
struct VehicleLightData {
    std::vector<VehicleMirrorBinding> mirrorBindings;
    std::vector<RwFrame*> indicatorPositionsLF, indicatorPositionsRF, indicatorPositionsLR, indicatorPositionsRR;
    vehmaterial::Owned privateLightGeometry;
    // === �����͵ƹ�ڵ� ===
    std::vector<RwFrame*> headlightsL, headlightsR;
    std::vector<RwFrame*> taillightsL, taillightsR;
    std::vector<RwFrame*> taillights2L, taillights2M, taillights2R;
    std::vector<RwFrame*> brakesL, brakesM, brakesR;
    std::vector<RwFrame*> reversingL, reversingR;
    std::vector<RwFrame*> indicatorsLF, indicatorsRF, indicatorsLR, indicatorsRR;
    std::vector<RwFrame*> carplates;
    std::vector<RwFrame*> foglightsL, foglightsR;
    std::vector<RwFrame*> foglights; // ����������(foglights_*)

    // === ����dummy��(������/�ԳƵȻ�׼) ===
    RwFrame* dHeadlights{ nullptr }, * dHeadlights1{ nullptr }, * dBrakelights{ nullptr }, * dBrakelightsM{ nullptr }, * dReversing{ nullptr };
    RwFrame* dTaillights{ nullptr }, * dTaillights1{ nullptr }, * dHeadlights2{ nullptr }, * dTaillights2{ nullptr }, * dIndicatorsF{ nullptr };
    RwFrame* dIndicatorsR{ nullptr }, * dFoglights{ nullptr }, * dExhaust{ nullptr };

    // === 警笛灯系统 (siren_<组>_<[序号]_><颜色序列>) ===
    std::map<std::string, SirenLightGroup> sirenGroups;
    bool hasSiren{ false };

    // === engineon 节点 (engineon / engineon<数字>): 引擎开时常亮 lightson ===
    std::vector<RwFrame*> engineOnFrames;
    std::vector<TaxiLightNode> taxiLightFrames;
    bool taxiExtrasResolved{};
    std::vector<RwFrame*> headlightPositions, headlight1Positions, headlight2Positions;

    // === 转向灯位置 dummy 列表(支持多个 indicators_f / indicators_r) ===
    std::vector<RwFrame*> indicatorsFList;
    std::vector<RwFrame*> indicatorsRList;

    // === ����֧�� ===
    std::vector<RwFrame*> puplightsNodes;
    std::vector<float>    puplightsAngles;
    std::vector<RwMatrix> puplightsOrigMatrices;
    bool puplightsHas{ false };
    bool puplightsTargetOn{ false };
    bool puplightsCurOn{ false };
    float puplightsAnim{ 0.0f };
    unsigned int puplightsAnimStartTime{ 0 };
    bool puplightsBusy{ false };
    bool puplightsClosingPending{ false };
    uint32_t puplightsClosingStartMs{ 0 };
    bool lastBaseFrontOn{ false };
    bool puplightsWasOffBeforeNightAutoOn{ false };
    bool lastAutoFrontOnRaw{ false };
    bool puplightsUserClosed{ false };

    // === �󶨹��� ===
    std::vector<BoundAnchor> boundAnchors;
    std::vector<RwFrame*> boundBySuffix;
    std::vector<PartStateGroup> partStateGroups;
    std::vector<RwFrame*> okDamControlled;

    // === �û��л�/״̬ ===
    bool userFrontOff{ false };
    bool userFrontOn{ false };
    enum class BlinkMode : uint8_t { Off, Left, Right, Hazard } blinkMode{ BlinkMode::Off };
    bool userFogOn{ false };
    bool userFogOff{ false }; // Manual choice overrides weather until vehicle light state resets.

    // === �������״̬ ===

    // === ��ͼTXD�� ===
    bool texSwitchEnabled{ false };
    int  mvlTxdSlot{ -1 };
    bool lightsInitialized{ false };
    void* initializedRwClump{ nullptr };
    int   initializedModelIndex{ -1 };
    void* initializedRootFrame{ nullptr };

    // === 缓存 headlights/taillights 相对于车辆的本地偏移 ===
    CVector cachedHeadlightsLocalPos{ 0.0f, 0.0f, 0.0f };
    CVector cachedTaillightsLocalPos{ 0.0f, 0.0f, 0.0f };
    CVector cachedHeadlightsLocalFwd{ 0.0f, 1.0f, 0.0f };
    bool    hasHeadlightsCache{ false };
    bool    hasTaillightsCache{ false };
    // 主尾灯(5110/5111)当前使用的位置源帧;
    // 若 taillights1/taillights2 被用作主尾灯兜底, 独立绘制时跳过它避免重复
    RwFrame* taillightCacheFrame{ nullptr };

    // === Vanilla light local coordinates from CVehicleModelInfo::m_avDummyPos (right-side lights) ===
    // The game's PreprocessHierarchy() destroys the headlights/taillights frames but saves their
    // positions in m_avDummyPos[0] (right headlight) and m_avDummyPos[1] (right taillight).
    // Used as RTX light source fallback when dHeadlights/dTaillights are null (vanilla vehicles).
    CVector vanillaHeadlightLocalPos{ 0.0f, 0.0f, 0.0f };
    CVector vanillaTaillightLocalPos{ 0.0f, 0.0f, 0.0f };
    bool    hasVanillaHeadlightPos{ false };
    bool    hasVanillaTaillightPos{ false };
    CVector vanillaExhaustLocalPos{ 0.0f, 0.0f, 0.0f };
    bool    hasVanillaExhaustPos{ false };

    // === 尾气 emitter 板 (方案B: 共享 exhaust_quad.dff 挂到车辆 clump) ===
    // 位置 = 可见尾气 quad 的本地位置(vanillaExhaustLocalPos)，双排气管镜像第二块
    // Root-owned for lifetime; emitter pose follows its live socket every render.
    RwFrame* exhaustPlateFrame{ nullptr };
    RpAtomic* exhaustPlateAtomic{ nullptr };
    RwFrame* exhaustPlateFrame2{ nullptr };
    RpAtomic* exhaustPlateAtomic2{ nullptr };
    void*   exhaustPlateClump{ nullptr };   // 板子挂载时的 clump（释放安全判断用）
    bool    exhaustDblFlag{ false };   // DBL_EXHAUST 缓存（初始化时读一次，避免逐帧碰 handling 指针）
    bool    exhaustNoFlag{ false };    // NO_EXHAUST 缓存

    // === 第二排气管 exhaust2（帧名 exhaust2 / exhaust2_dummy, 逻辑同 exhaust） ===
    RwFrame* dExhaust1{ nullptr };
    CVector cachedExhaust1LocalPos{ 0.0f, 0.0f, 0.0f };
    bool    hasExhaust1Pos{ false };
    RwFrame* exhaust1PlateFrame{ nullptr };
    RpAtomic* exhaust1PlateAtomic{ nullptr };
    RwFrame* exhaust1PlateFrame2{ nullptr };
    RpAtomic* exhaust1PlateAtomic2{ nullptr };
    void*   exhaust1PlateClump{ nullptr };
    RwFrame* dExhaust2{ nullptr };
    CVector cachedExhaust2LocalPos{ 0.0f, 0.0f, 0.0f };
    bool    hasExhaust2Pos{ false };
    RwFrame* exhaust2PlateFrame{ nullptr };
    RpAtomic* exhaust2PlateAtomic{ nullptr };
    RwFrame* exhaust2PlateFrame2{ nullptr };
    RpAtomic* exhaust2PlateAtomic2{ nullptr };
    void*   exhaust2PlateClump{ nullptr };

    ~VehicleLightData();

    VehicleLightData() = default;
    VehicleLightData(CVehicle*) {}
};
// ----------------------
// ȫ����չ����������extern��ֻ������һ�Σ������� main/cpp �У�
// ----------------------
extern plugin::VehicleExtendedData<VehicleLightData> gData;

/**
 * @file vehicle_light_nodes.h
 * @brief ���峵���ƹ���صĽڵ��������������顢���ߺ�����
 */
namespace vehlight {


    /// ----------------------
    /// ö�� LightDummyType
    /// ----------------------
    /**
     * @enum LightDummyType
    * @brief �ƹ� dummy/frame �����ͣ�����������Ⱦ��Ч/��ɫ��
    */
    enum class LightDummyType {
        FrontHeadlights,    ///< ǰ���
        FrontHeadlights2,   ///< ����ǰ���
        FrontIndicator,     ///< ǰת���
        RearTaillights2,    ///< ����β��
        RearBrake,          ///< ɲ����
        RearReverse,        ///< ������
        RearIndicator,      ///< ��ת���
        Other               ///< ����
    };


    // =========================
    // Mesh/Dummy���Ƴ�����
    // ÿ������Ϊ������ͬ��λ�ĵƹ�mesh/frame��������
    // =========================
    inline constexpr std::array<std::string_view, 1> kMeshHeadlightLNames{ "headlight_l" };    ///< ��ǰ���
    inline constexpr std::array<std::string_view, 1> kMeshHeadlightRNames{ "headlight_r" };    ///< ��ǰ���
    inline constexpr std::array<std::string_view, 1> kMeshTaillightLNames{ "taillight_l" };    ///< ��β��
    inline constexpr std::array<std::string_view, 1> kMeshTaillightRNames{ "taillight_r" };    ///< ��β��
    inline constexpr std::array<std::string_view, 1> kMeshTaillight2LNames{ "taillight2_l" };  ///< �����β��
    inline constexpr std::array<std::string_view, 1> kMeshTaillight2MNames{ "taillight2_m" };  ///< �м����β��
    inline constexpr std::array<std::string_view, 1> kMeshTaillight2RNames{ "taillight2_r" };  ///< �Ҷ���β��
    inline constexpr std::array<std::string_view, 3> kMeshReversingLNames{ "reversinglight_l", "reversing_l", "rev_l" }; ///< �������
    inline constexpr std::array<std::string_view, 3> kMeshReversingRNames{ "reversinglight_r", "reversing_r", "rev_r" }; ///< �����ҵ�
    inline constexpr std::array<std::string_view, 4> kMeshIndicatorLFNames{ "indicator_lf", "turn_lf", "indicator2_lf", "turn2_lf" }; ///< ��ǰת���
    inline constexpr std::array<std::string_view, 4> kMeshIndicatorRFNames{ "indicator_rf", "turn_rf", "indicator2_rf", "turn2_rf" }; ///< ��ǰת���
    inline constexpr std::array<std::string_view, 4> kMeshIndicatorLRNames{ "indicator_lr", "turn_lr", "indicator2_lr", "turn2_lr" }; ///< ���ת���
    inline constexpr std::array<std::string_view, 4> kMeshIndicatorRRNames{ "indicator_rr", "turn_rr", "indicator2_rr", "turn2_rr" }; ///< �Һ�ת���
    inline constexpr std::array<std::string_view, 2> kMeshBrakeLNames{ "brakelight_l", "brake_l" };  ///< ��ɲ����
    inline constexpr std::array<std::string_view, 2> kMeshBrakeMNames{ "brakelight_m", "brake_m" };  ///< ��ɲ����
    inline constexpr std::array<std::string_view, 2> kMeshBrakeRNames{ "brakelight_r", "brake_r" };  ///< ��ɲ����
    inline constexpr std::array<std::string_view, 1> kMeshCarplateNames{ "carplate" };                ///< ����
    inline constexpr std::array<std::string_view, 1> kMeshPuplightsNames{ "puplights" };              ///< pop-up�ƽڵ㣨����ʽ��ƣ�

    inline constexpr std::array<std::string_view, 1> kMeshFoglightLNames{ "foglight_l" };             ///< ������
    inline constexpr std::array<std::string_view, 1> kMeshFoglightRNames{ "foglight_r" };             ///< ������
    inline constexpr std::array<std::string_view, 1> kMeshFoglightNames{ "foglights" };               ///< ����(������)

    // Dummy �ڵ�����أ���dummy�ڵ����صƹ���֣�
    inline constexpr std::array<std::string_view, 1> kDummyHeadlightsNames{ "headlights" };
    inline constexpr std::array<std::string_view, 1> kDummyHeadlights1Names{ "headlights1" };
    inline constexpr std::array<std::string_view, 1> kDummyHeadlights2Names{ "headlights2" };
    inline constexpr std::array<std::string_view, 1> kDummyTaillightsNames{ "taillights" };
    inline constexpr std::array<std::string_view, 1> kDummyTaillights1Names{ "taillights1" };
    inline constexpr std::array<std::string_view, 1> kDummyTaillights2Names{ "taillights2" };
    inline constexpr std::array<std::string_view, 3> kDummyReversingNames{ "reversinglights", "reversings", "revs" };
    inline constexpr std::array<std::string_view, 1> kDummyIndicatorsLFNames{"indicators_lf"};
    inline constexpr std::array<std::string_view, 1> kDummyIndicatorsRFNames{"indicators_rf"};
    inline constexpr std::array<std::string_view, 1> kDummyIndicatorsLRNames{"indicators_lr"};
    inline constexpr std::array<std::string_view, 1> kDummyIndicatorsRRNames{"indicators_rr"};
    inline constexpr std::array<std::string_view, 4> kDummyIndicatorsFNames{ "indicators_f", "turn_f", "indicators2_f", "turn2_f" };
    inline constexpr std::array<std::string_view, 4> kDummyIndicatorsRNames{ "indicators_r", "turn_r", "indicators2_r", "turn2_r" };
    inline constexpr std::array<std::string_view, 2> kDummyBrakelightsNames{ "brakelights", "brakes" };
    inline constexpr std::array<std::string_view, 2> kDummyBrakelightsMNames{ "brakelightsm", "brakesm" };
    inline constexpr std::array<std::string_view, 1> kDummyFoglightsNames{ "foglights" };
    inline constexpr std::array<std::string_view, 2> kDummyExhaustNames{ "exhaust", "exhaust_dummy" };
    inline constexpr std::array<std::string_view, 2> kDummyExhaust1Names{ "exhaust1", "exhaust1_dummy" };
    inline constexpr std::array<std::string_view, 2> kDummyExhaust2Names{ "exhaust2", "exhaust2_dummy" };

    // �������ṹ dummy ����
    inline constexpr std::string_view kDummyBoot = "boot_dummy";
    inline constexpr std::string_view kDummyBumpRear = "bump_rear_dummy";
    inline constexpr std::string_view kDummyBumpFront = "bump_front_dummy";
    inline constexpr std::string_view kDummyBonnet = "bonnet_dummy";
    inline constexpr std::string_view kDummyWindscreen = "windscreen_dummy";
    inline constexpr std::string_view kDummyDoorLF = "door_lf_dummy";
    inline constexpr std::string_view kDummyDoorRF = "door_rf_dummy";
    inline constexpr std::string_view kDummyDoorLR = "door_lr_dummy";
    inline constexpr std::string_view kDummyDoorRR = "door_rr_dummy";
    inline constexpr std::string_view kDummyWingLF = "wing_lf_dummy";
    inline constexpr std::string_view kDummyWingRF = "wing_rf_dummy";
    inline constexpr std::string_view kDummyWingLR = "wing_lr_dummy";
    inline constexpr std::string_view kDummyWingRR = "wing_rr_dummy";
    inline constexpr std::string_view kDummyForkFront = "fork_front";
    inline constexpr std::string_view kDummyForksRear = "forks_rear";

    // ������ͼ��
    inline constexpr std::string_view kTexLightsOff = "lights";
    inline constexpr std::string_view kTexLightsOn = "lightson";

    // ״̬��׺Լ��
    inline constexpr std::string_view kState_ok = "_ok";
    inline constexpr std::string_view kState_dam = "_dam";

    // ===========================
    // �ַ����������ߺ���
    // ===========================
    /**
     * @brief �ж��ַ����Ƿ���ָ����׺��β
     */
    inline bool HasSuffix(std::string_view s, std::string_view suffix) {
        return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
    }
    /**
     * @brief �ж��ַ����Ƿ���ָ��ǰ׺��ͷ
     */
    inline bool StartsWith(std::string_view s, std::string_view prefix) {
        return s.substr(0, prefix.size()) == prefix;
    }
    /**
     * @brief ��ȡ״̬��׺ _ok/_dam
     */
    inline std::string_view ExtractStateSuffix(std::string_view n) {
        if (HasSuffix(n, kState_ok))  return kState_ok;
        if (HasSuffix(n, kState_dam)) return kState_dam;
        return {};
    }
    /**
     * @brief ȥ��״̬��׺��õ�������
     */
    inline std::string_view StripState(std::string_view n) {
        const auto st = ExtractStateSuffix(n);
        if (!st.empty()) n.remove_suffix(st.size());
        return n;
    }

    // ���ڹ���dummy��׺�복����λdummy����ӳ�䶨��
    inline constexpr std::string_view kComponentDummyNames[] = { kDummyBoot, kDummyBumpRear, kDummyBumpFront, kDummyBonnet, kDummyWindscreen, kDummyDoorLF, kDummyDoorRF, kDummyDoorLR, kDummyDoorRR, kDummyWingLF, kDummyWingRF, kDummyWingLR, kDummyWingRR, kDummyForkFront, kDummyForksRear };


    /**
     * @brief ���ݽڵ���������Ŀ�겿�� dummy ��
     * @return Ŀ��dummy������δƥ�����
     */
    // Only mesh names supported by the texture collector are recovered.
    inline bool IsRecoverableMeshName(const char* text) {
        if (!text) return false;
        auto name = StripState(text);
        auto matches = [&](const auto& bases) {
            for (auto base : bases) if (name == base) return true;
            return false;
        };
        if (name.substr(0,6)=="siren_" || name.substr(0,7)=="siren2_" ||
            name.substr(0,8)=="engineon") return true;
        if (matches(kDummyHeadlightsNames) || matches(kDummyHeadlights1Names) || matches(kDummyHeadlights2Names) ||
            matches(kDummyTaillightsNames) || matches(kDummyTaillights1Names) || matches(kDummyTaillights2Names) ||
            matches(kDummyBrakelightsNames) || matches(kDummyBrakelightsMNames) || matches(kDummyReversingNames) ||
            matches(kDummyIndicatorsLFNames) || matches(kDummyIndicatorsRFNames) || matches(kDummyIndicatorsLRNames) || matches(kDummyIndicatorsRRNames) || matches(kDummyIndicatorsFNames) || matches(kDummyIndicatorsRNames) || matches(kDummyFoglightsNames)) return true;
        return matches(kMeshHeadlightLNames) || matches(kMeshHeadlightRNames) ||
            matches(kMeshTaillightLNames) || matches(kMeshTaillightRNames) ||
            matches(kMeshTaillight2LNames) || matches(kMeshTaillight2MNames) || matches(kMeshTaillight2RNames) ||
            matches(kMeshBrakeLNames) || matches(kMeshBrakeMNames) || matches(kMeshBrakeRNames) ||
            matches(kMeshReversingLNames) || matches(kMeshReversingRNames) ||
            matches(kMeshIndicatorLFNames) || matches(kMeshIndicatorRFNames) ||
            matches(kMeshIndicatorLRNames) || matches(kMeshIndicatorRRNames) ||
            matches(kMeshCarplateNames) || matches(kMeshFoglightLNames) ||
            matches(kMeshFoglightRNames) || matches(kMeshFoglightNames);
    }

    inline bool IsComponentFrameName(std::string_view name) {
        name = StripState(name);
        if (HasSuffix(name, "_hi")) name.remove_suffix(3);
        for (auto dummy : kComponentDummyNames) {
            if (name == dummy || name == dummy.substr(0, dummy.size() - 6)) return true;
        }
        return false;
    }

    inline RwFrame* FindAncestorPart(RwFrame* node) {
        for (auto parent = node ? RwFrameGetParent(node) : nullptr; parent; parent = RwFrameGetParent(parent)) {
            const char* name = GetFrameNodeName(parent);
            if (name && IsComponentFrameName(name)) return parent;
        }
        return nullptr;
    }



    /**
     * @brief ���������ڵ���
     * @param base       ������
     * @param bindingSuffix  �󶨺�׺
     * @param stateSuffix    ״̬��׺
     * @return ƴ�Ϻ������
     */
    inline std::string BuildName(std::string_view base,
        std::string_view bindingSuffix = {},
        std::string_view stateSuffix = {}) {
        std::string out(base);
        if (!bindingSuffix.empty()) out += std::string(bindingSuffix);
        if (!stateSuffix.empty())   out += std::string(stateSuffix);
        return out;
    }

    /**
     * @brief ��puplights�ڵ����н������Ƕ�
     * @param name ͨ������puplight_l_120
     * @return �Ƕȣ��ȣ���δ�ȡ�ɹ�����0
     */
    inline float ParsePuplightsAngle(std::string_view name) {
        auto idx = name.rfind('_');
        if (idx == std::string_view::npos || idx + 1 >= name.size()) return 0.0f;
        try { return std::stof(std::string(name.substr(idx + 1))); }
        catch (...) { return 0.0f; }
    }

    // ============================================================
    // 警笛灯命名约定:
    //   siren_<组>_<[序号]_><颜色序列>     普通灯
    //   siren2_<组>_<[序号]_><颜色序列>    镜像灯(网格+球灯复制到对称侧)
    //   time_siren_<组>_<毫秒>             该组每步时长(覆盖全局 StepMs)
    //   组名: 循环状态 key（不许含 '_'，不许叫 off）
    //   序号: 可选, 1-based, 缺省=1（同组多个灯时用来排顺序）
    //   颜色序列: 每步一个 token, 可重复, 可含 off(灭步)
    // ============================================================
    inline constexpr std::string_view kSirenPrefix = "siren_";
    inline constexpr std::string_view kSiren2Prefix = "siren2_";
    inline constexpr std::string_view kSirenStaticPrefix = "siren_static_";
    inline constexpr std::string_view kSiren2StaticPrefix = "siren2_static_";
    inline constexpr std::string_view kSirenTimePrefix = "time_siren_";

    /**
     * @brief 颜色 token -> 亮/灭状态（固定调色板）
     */
    inline bool ParseSirenColorToken(std::string_view tok, SirenStepColor& out) {
        struct ColorEntry { const char* name; unsigned char r, g, b; };
        static const ColorEntry kColors[] = {
            { "red",   255,   0,   0 },
            { "blue",    0,   0, 255 },
            { "white", 255, 255, 255 },
            { "amber", 255, 200,  20 },
            { "yellow",255, 255,   0 },
            { "green",   0, 255,   0 },
        };
        if (tok == "off") {
            out.on = false;
            out.color = CRGBA(0, 0, 0, 255);
            return true;
        }
        for (const auto& c : kColors) {
            if (tok == c.name) {
                out.on = true;
                out.color = CRGBA(c.r, c.g, c.b, 255);
                return true;
            }
        }
        return false;
    }

    /**
     * @brief 颜色序列 token 解析: 支持下划线分隔(red_blue)与拼接(redblue)两种写法
     *        "redblue" → [red, blue]; "redblueoff" → [red, blue, off]
     */
    inline bool ParseSirenColorSequence(std::string_view tok, std::vector<SirenStepColor>& out) {
        if (tok.empty()) return false;
        SirenStepColor sc;
        if (ParseSirenColorToken(tok, sc)) {
            out.push_back(sc);
            return true;
        }
        // 贪婪拆解(最长优先): 调色板内名字从左到右逐段匹配
        static const char* kNames[] = { "white", "amber", "yellow", "green", "blue", "red", "off" };
        std::vector<SirenStepColor> tmp;
        size_t pos = 0;
        while (pos < tok.size()) {
            bool matched = false;
            for (const char* n : kNames) {
                size_t len = std::strlen(n);
                if (pos + len <= tok.size() && tok.substr(pos, len) == n) {
                    if (ParseSirenColorToken(std::string_view(n, len), sc)) {
                        tmp.push_back(sc);
                        pos += len;
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched) return false;
        }
        for (const auto& s : tmp) out.push_back(s);
        return true;
    }

    /**
     * @brief 解析 siren_ / siren2_ / siren_static_ / siren2_static_ 节点名
     * @return false = 名字无效（组名/序号/颜色 token 非法）
     */
    inline bool ParseSirenNodeName(std::string_view name, std::string& group, SirenLightNode& node) {
        node.isDash = false;
        node.mirror = false;
        node.isStatic = false;
        std::string_view rest;
        if (name.size() > kSiren2StaticPrefix.size()
            && name.substr(0, kSiren2StaticPrefix.size()) == kSiren2StaticPrefix) {
            node.mirror = true;
            node.isStatic = true;
            rest = name.substr(kSiren2StaticPrefix.size());
        }
        else if (name.size() > kSirenStaticPrefix.size()
            && name.substr(0, kSirenStaticPrefix.size()) == kSirenStaticPrefix) {
            node.isStatic = true;
            rest = name.substr(kSirenStaticPrefix.size());
        }
        else if (name.size() > kSiren2Prefix.size()
            && name.substr(0, kSiren2Prefix.size()) == kSiren2Prefix) {
            node.mirror = true;
            rest = name.substr(kSiren2Prefix.size());
        }
        else if (name.size() > kSirenPrefix.size()
            && name.substr(0, kSirenPrefix.size()) == kSirenPrefix) {
            rest = name.substr(kSirenPrefix.size());
        }
        else
            return false;
        if (rest.empty())
            return false;

        // 按 '_' 拆 token
        std::vector<std::string_view> toks;
        size_t pos = 0;
        while (pos <= rest.size()) {
            size_t sep = rest.find('_', pos);
            if (sep == std::string_view::npos) sep = rest.size();
            toks.push_back(rest.substr(pos, sep - pos));
            if (sep == rest.size()) break;
            pos = sep + 1;
        }
        if (toks.empty() || toks[0].empty())
            return false;

        // Reserved scheduler key; dash is a light type, not a user group.
        // dash / dash1 / dash2 ... identify material-color lights, not arbitrary groups.
        const auto tag = toks[0];
        bool dashTag = tag.size() >= 4 && tag.substr(0, 4) == "dash";
        for (size_t j = 4; dashTag && j < tag.size(); ++j)
            if (tag[j] < '0' || tag[j] > '9') dashTag = false;
        node.isDash = dashTag && !node.isStatic;
        group = node.isDash ? "@" + std::string(tag) : std::string(tag);
        int i = 1;

        // 可选序号
        node.startStep = 1;
        if (i < (int)toks.size() && !toks[i].empty() && std::isdigit((unsigned char)toks[i][0])) {
            try { node.startStep = std::stoi(std::string(toks[i])); }
            catch (...) { return false; }
            if (node.startStep < 1) return false;
            i++;
        }

        // 颜色序列（至少一个）
        if (i >= (int)toks.size())
            return false;
        node.steps.clear();
        for (; i < (int)toks.size(); i++) {
            if (!ParseSirenColorSequence(toks[i], node.steps))
                return false;
        }
        return true;
    }

    /**
     * @brief 解析 time_siren_<组>_<毫秒> 元数据帧
     * @return false = 名字无效
     */
    inline bool ParseSirenTimeName(std::string_view name, std::string& group, int& ms) {
        if (name.size() <= kSirenTimePrefix.size())
            return false;
        std::string_view rest = name.substr(kSirenTimePrefix.size());
        size_t sep = rest.rfind('_');
        if (sep == std::string_view::npos || sep == 0 || sep + 1 >= rest.size())
            return false;
        std::string_view g = rest.substr(0, sep);
        std::string_view msStr = rest.substr(sep + 1);
        for (char c : msStr)
            if (!std::isdigit((unsigned char)c)) return false;
        try { ms = std::stoi(std::string(msStr)); }
        catch (...) { return false; }
        if (ms < 50) return false;
        group = std::string(g);
        return true;
    }

    /**
     * @brief 设置 frame 上所有 atomic 的材质色（警笛灯变色用）
     */
    inline void SetFrameMaterialColor(RwFrame* f, const CRGBA& col) {
        if (!f) return;
        void* data = const_cast<CRGBA*>(&col);
        // ★ 递归子树(dummy → mesh 子帧 → 几何体)
        RwFrameForAllObjects(f, [](RwObject* obj, void* d)->RwObject* {
            if (RwObjectGetType(obj) == rpATOMIC) {
                RpAtomic* atomic = reinterpret_cast<RpAtomic*>(obj);
                vehmaterial::SetAtomicColor(atomic,*static_cast<const RwRGBA*>(d));
            }
            return obj;
            }, data);
        RwFrameForAllChildren(f, [](RwFrame* child, void* d)->RwFrame* {
            SetFrameMaterialColor(child, *reinterpret_cast<CRGBA*>(d));
            return child;
            }, data);
    }

    struct SirenCollectCtx {
        CVehicle* v;
        VehicleLightData* d;
        std::map<std::string, int> times;   // time_siren_<组>_<ms> 收集
    };

    /// [临时诊断] 递归列出名字含 "siren"(不区分大小写) 的帧
    struct SirenNameCtx { bool logged; };
    inline RwFrame* SirenNameWalkCB(RwFrame* frame, void* data) {
        auto* c = reinterpret_cast<SirenNameCtx*>(data);
        const char* nm = GetFrameNodeName(frame);
        if (nm) {
            std::string lower(nm);
            for (auto& ch : lower) ch = (char)tolower((unsigned char)ch);
            if (lower.find("siren") != std::string::npos) {
                FILE* fl = nullptr;
                PluginLogFopenS(&fl, GameLogPath("VehLightsDebug.txt"), "a");
                if (fl) {
                    fprintf(fl, "[SirenName] '%s'\n", nm);
                    fclose(fl);
                }
                c->logged = true;
            }
        }
        RwFrameForAllChildren(frame, SirenNameWalkCB, data);
        return frame;
    }

    /// 递归回调: 收集 siren_/siren2_ 节点 + time_siren_ 时长
    inline RwFrame* SirenCollectCB(RwFrame* frame, void* data) {
        auto* ctx = reinterpret_cast<SirenCollectCtx*>(data);
        const char* nm = GetFrameNodeName(frame);
        if (nm) {
            std::string group;
            SirenLightNode node;
            if (ParseSirenNodeName(nm, group, node)) {
                node.frame = frame;
                auto it = ctx->d->sirenGroups.find(group);
                if (it == ctx->d->sirenGroups.end())
                    it = ctx->d->sirenGroups.emplace(group, SirenLightGroup{}).first;
                it->second.nodes.push_back(node);
            }
            else if (ParseSirenTimeName(nm, group, node.startStep)) {
                // node.startStep 临时存放毫秒值
                ctx->times[group] = node.startStep;
            }
            else if (nm[0] == 's' && std::strncmp(nm, "siren", 5) == 0) {
                // ★ 名字以 siren 开头但解析失败 → 无效节点名
                FILE* f = nullptr;
                PluginLogFopenS(&f, GameLogPath("VehLightsDebug.txt"), "a");
                if (f) {
                    fprintf(f, "[Siren] invalid node name: '%s' (model=%d)\n",
                        nm, ctx->v ? ctx->v->m_nModelIndex : -1);
                    fclose(f);
                }
            }
        }
        RwFrameForAllChildren(frame, SirenCollectCB, data);
        return frame;
    }

    // ============================================================
    // engineon 节点: 帧名 engineon / engineon<数字>(如 engineon1, engineon5)
    //   引擎开 + 未爆炸 + 部件未掉落 → 常亮 lightson 贴图
    // ============================================================
    struct EngineOnCtx { VehicleLightData* d; };

    inline constexpr const char* kTaxiExtraOff[] = {
        "taxilight_extra1", "taxilight_extra2", "taxilight_extra3",
        "taxilight_extra4", "taxilight_extra5", "taxilight_extra6"
    };
    inline constexpr const char* kTaxiExtraOn[] = {
        "taxilight_signon1", "taxilight_signon2", "taxilight_signon3",
        "taxilight_signon4", "taxilight_signon5", "taxilight_signon6"
    };

    inline RpAtomic* CollectNativeTaxiExtra(RpAtomic* atomic, void* context) {
        auto* geometry = RpAtomicGetGeometry(atomic);
        if (!geometry || RpGeometryGetNumMaterials(geometry) != 1) return atomic;
        auto* texture = RpMaterialGetTexture(RpGeometryGetMaterial(geometry, 0));
        if (!texture) return atomic;
        const char* name = RwTextureGetName(texture);
        for (unsigned i = 0; i < std::size(kTaxiExtraOff); ++i) {
            if (std::strcmp(name, kTaxiExtraOff[i]) == 0 || std::strcmp(name, kTaxiExtraOn[i]) == 0) {
                auto& data = *static_cast<VehicleLightData*>(context);
                data.taxiLightFrames.push_back({RpAtomicGetFrame(atomic), i + 1, atomic});
                break;
            }
        }
        return atomic;
    }

    /// 递归回调: 收集 engineon / engineon<数字> 帧
    inline RwFrame* EngineOnCollectCB(RwFrame* frame, void* data) {
        auto* ctx = reinterpret_cast<EngineOnCtx*>(data);
        const char* nm = GetFrameNodeName(frame);
        if (nm && std::strlen(nm) == 16 && !std::strncmp(nm, "taxilight_extra", 15) &&
            nm[15] >= '1' && nm[15] <= '6') {
            ctx->d->taxiLightFrames.push_back({frame, 0});
        }
        if (nm) {
            constexpr const char* kPrefix = "engineon";
            constexpr size_t kLen = 8;
            if (std::strncmp(nm, kPrefix, kLen) == 0) {
                bool valid = true;
                for (const char* p = nm + kLen; *p; ++p) {
                    if (!std::isdigit((unsigned char)*p)) { valid = false; break; }
                }
                if (valid)
                    ctx->d->engineOnFrames.push_back(frame);
            }
        }
        RwFrameForAllChildren(frame, EngineOnCollectCB, data);
        return frame;
    }

    /**
     * @brief 收集全车 engineon 节点
     */
    inline void CollectEngineOnNodes(CVehicle* v, VehicleLightData& d) {
        d.engineOnFrames.clear();
        d.taxiLightFrames.clear();
        d.taxiExtrasResolved = false;
        if (!v || !v->m_pRwClump) return;
        RpClump* cl = reinterpret_cast<RpClump*>(v->m_pRwClump);
        RwFrame* root = CClumpModelInfo::GetFrameFromName(cl, "root");
        if (!root) root = RpClumpGetFrame(cl);
        if (!root) return;
        EngineOnCtx ctx{ &d };
        RwFrameForAllChildren(root, EngineOnCollectCB, &ctx);
    }

    // ============================================================
    // 镜像灯: siren2_ dummy 只把 RTX 灯光镜像到对称侧, 网格不克隆
    //   (网格由建模者在两侧各自放置; 镜像帧仅提供镜像侧球灯的位置)
    //   镜像帧矩阵 = 原帧矩阵 x 取反(父帧本地空间), 父帧与车体对齐时即左右镜像
    // ============================================================
    inline void SirenMirrorBuild(CVehicle* v, SirenLightNode& node) {
        if (!v || !node.frame || node.mirrorFrame) return;
        if (!node.mirror) return;
        RwFrame* parent = RwFrameGetParent(node.frame);
        if (!parent) return;

        RwFrame* mf = RwFrameCreate();
        if (!mf) return;
        RwMatrix* sm = RwFrameGetMatrix(node.frame);
        RwMatrix* mm = RwFrameGetMatrix(mf);
        *mm = *sm;
        mm->pos.x = -mm->pos.x;   // 父帧本地空间 x 取反 → 左右镜像
        RwMatrixUpdate(mm);
        RwFrameAddChild(parent, mf);
        node.mirrorFrame = mf;
    }

    // ============================================================
    // 部件绑定收集: 扫描节点子树里带部件后缀的帧(_wrf/_bfront 等),
    //   记录绑定的部件与 _ok/_dam 变体 —— 灯光随部件状态熄灭
    // ============================================================
    struct SirenBindWalkCtx { CVehicle* v; SirenLightNode* node; };

    // 前向声明(定义在文件下方)
    inline RwFrame* FindBoundPartForDummy(CVehicle* v, RwFrame* dummy);

    inline RwFrame* SirenBindWalkCB(RwFrame* frame, void* data) {
        auto* ctx = reinterpret_cast<SirenBindWalkCtx*>(data);
        const char* nm = GetFrameNodeName(frame);
        if (nm) {
            RwFrame* part = FindBoundPartForDummy(ctx->v, frame);
            if (part) {
                SirenPartBinding* b = nullptr;
                for (auto& x : ctx->node->bindings)
                    if (x.part == part) { b = &x; break; }
                if (!b) {
                    ctx->node->bindings.push_back(SirenPartBinding{ part });
                    b = &ctx->node->bindings.back();
                }
                if (HasSuffix(nm, kState_dam)) b->hasDam = true;
                else if (HasSuffix(nm, kState_ok)) b->hasOk = true;
                else b->hasPlain = true;
            }
        }
        RwFrameForAllChildren(frame, SirenBindWalkCB, data);
        return frame;
    }

    /**
     * @brief 收集全车 siren 节点并计算各组循环长度
     */
    inline void CollectSirenLights(CVehicle* v, VehicleLightData& d) {
        d.sirenGroups.clear();
        d.hasSiren = false;
        if (!v || !v->m_pRwClump) return;

        RpClump* cl = reinterpret_cast<RpClump*>(v->m_pRwClump);
        RwFrame* root = CClumpModelInfo::GetFrameFromName(cl, "root");
        if (!root) root = RpClumpGetFrame(cl);
        if (!root) return;

        SirenCollectCtx ctx{ v, &d };
        RwFrameForAllChildren(root, SirenCollectCB, &ctx);

        // time_siren_<组>_<ms>: 组步长覆盖(仅对已存在的组生效)
        for (const auto& kv : ctx.times) {
            auto it = d.sirenGroups.find(kv.first);
            if (it != d.sirenGroups.end())
                it->second.stepMs = kv.second;
            // Existing time_siren_dashN markers address the dedicated dash light ID.
            auto dashIt = d.sirenGroups.find("@" + kv.first);
            if (dashIt != d.sirenGroups.end()) dashIt->second.stepMs = kv.second;
        }

        for (auto& kv : d.sirenGroups) {
            int cyc = 0;
            for (const auto& n : kv.second.nodes) {
                // ★ static 灯不参与组循环长度计算(永远亮, 不占用步骤)
                if (n.isStatic) continue;
                cyc = std::max(cyc, n.startStep + (int)n.steps.size() - 1);
            }
            kv.second.cycleLength = cyc;
        }
        // 分配 RTX 球灯 id（每车独立, 与其它灯 5100-5220 错开; 镜像灯 +1000）
        {
            int id = 5300;
            for (auto& kv : d.sirenGroups)
                for (auto& n : kv.second.nodes)
                    n.lightId = id++;
        }
        // ★ siren2_ 镜像: 只镜像灯光(网格不克隆)
        for (auto& kv : d.sirenGroups)
            for (auto& n : kv.second.nodes)
                SirenMirrorBuild(v, n);

        // ★ 部件绑定收集: 子树里带部件后缀的帧 → 灯光随部件状态熄灭
        for (auto& kv : d.sirenGroups) {
            for (auto& n : kv.second.nodes) {
                n.bindings.clear();
                if (!n.frame) continue;
                SirenBindWalkCtx bc{ v, &n };
                SirenBindWalkCB(n.frame, &bc);
            }
        }
        d.hasSiren = !d.sirenGroups.empty();

        FILE* f = nullptr;
        PluginLogFopenS(&f, GameLogPath("VehLightsDebug.txt"), "a");
        if (f) {
            fprintf(f, "[Siren] model=%d groups=%zu texSwitch=%d\n",
                v->m_nModelIndex, d.sirenGroups.size(), d.texSwitchEnabled ? 1 : 0);
            for (const auto& kv : d.sirenGroups) {
                fprintf(f, "  group '%s' cycle=%d stepMs=%d nodes=%zu\n",
                    kv.first.c_str(), kv.second.cycleLength, kv.second.stepMs,
                    kv.second.nodes.size());
                for (const auto& n : kv.second.nodes)
                    fprintf(f, "    step=%d colors=%zu mirror=%d static=%d id=%d\n",
                        n.startStep, n.steps.size(), n.mirror ? 1 : 0,
                        n.isStatic ? 1 : 0, n.lightId);
            }
            // ★ [临时诊断] 收集到 0 组时, 列出模型里所有名字含 "siren" 的帧
            if (d.sirenGroups.empty()) {
                struct SirenNameCtx { bool logged; };
                SirenNameCtx nctx{ false };
                RwFrameForAllChildren(root, SirenNameWalkCB, &nctx);
                if (!nctx.logged)
                    fprintf(f, "[SirenName] (none found)\n");
            }
            fclose(f);
        }
    }

    /**
     * @brief 递归构建帧的世界矩阵
     * @param[in] frame 要计算的帧
     * @param[out] outWorld 变换结果
     */
    inline void BuildWorldMatrix(RwFrame* frame, RwMatrix& outWorld) {
        RwMatrixSetIdentity(&outWorld);
        if (!frame) return;
        RwFrame* chain[64] = { nullptr };
        int n = 0;
        for (RwFrame* f = frame; f && n < 64; f = RwFrameGetParent(f)) chain[n++] = f;
        for (int i = n - 1; i >= 0; --i) {
            RwMatrix tmp;
            RwMatrixMultiply(&tmp, &outWorld, RwFrameGetMatrix(chain[i]));
            RwMatrixCopy(&outWorld, &tmp);
        }
    }

    /**
 * @brief �����������겻����л�֡���ڵ�
 * @param[in] child �ӽڵ�
 * @param[in] newParent �¸��ڵ�
 * @return �Ƿ��л��ɹ�
 */



    /**
     * @brief �ռ�����puplight���ƽڵ���Ϣ���Ƕȡ���ʼ��̬�ȣ�
     */
    inline void CollectPuplights(CVehicle* v, VehicleLightData& d) {
        d.puplightsNodes.clear();
        d.puplightsAngles.clear();
        d.puplightsOrigMatrices.clear();
        d.puplightsHas = false;
        RpClump* cl = reinterpret_cast<RpClump*>(v->m_pRwClump);

        // Lambda�ص���ƥ�����Ʋ���������puplight�ڵ�
        auto cb = [](RwFrame* frame, void* data)->RwFrame* {
            VehicleLightData* d = reinterpret_cast<VehicleLightData*>(data);
            const char* nm = GetFrameNodeName(frame);
            if (!nm) return frame;

            if (std::strncmp(nm, "puplights_", 10) == 0 ||
                std::strncmp(nm, "puplight_l_", 11) == 0 ||
                std::strncmp(nm, "puplight_r_", 11) == 0) {

                float ang = vehlight::ParsePuplightsAngle(nm);
                d->puplightsNodes.push_back(frame);
                d->puplightsAngles.push_back(ang);
                RwMatrix* mat = RwFrameGetMatrix(frame);
                d->puplightsOrigMatrices.push_back(*mat);
                d->puplightsHas = true;
            }
            return frame;
            };

        // ��clump��ȡroot֡�����������ӽڵ�
        RwFrame* root = CClumpModelInfo::GetFrameFromName(cl, "root");
        if (!root) root = RpClumpGetFrame(cl);
        if (root) RwFrameForAllChildren(root, cb, &d);

        // ��ʼ�����ƶ�����ظ�״̬
        d.puplightsTargetOn = false;
        d.puplightsCurOn = false;
        d.puplightsAnim = 0.0f;
        d.puplightsAnimStartTime = 0;
        d.puplightsBusy = false;

        d.puplightsWasOffBeforeNightAutoOn = false;
        d.lastAutoFrontOnRaw = false;
        d.puplightsClosingPending = false;
        d.puplightsClosingStartMs = 0;
        d.lastBaseFrontOn = false;
    }


    /**
     * @brief ��ȡ֡���������꣨LTM pos�ֶ�ӳ�䣩
     */
    inline CVector FrameWorldPos(RwFrame* f) {
        return f ? *reinterpret_cast<const CVector*>(&RwFrameGetLTM(f)->pos) : CVector();
    }
    /**
     * @brief ��ȡ֡������up����
     */
    inline CVector FrameWorldUp(RwFrame* f) {
        if (!f) return CVector(0.0f, 0.0f, 1.0f);
        CVector localUp{ 0.0f, 0.0f, 1.0f };
        RwV3d up;
        RwV3dTransformVectors(&up, reinterpret_cast<const RwV3d*>(&localUp), 1, RwFrameGetLTM(f));
        return *reinterpret_cast<CVector*>(&up);
    }
    /**
     * @brief ��ȡ֡������forward����
     */
    inline CVector FrameWorldForward(RwFrame* f) {
        if (!f) return CVector(0.0f, 1.0f, 0.0f);
        CVector localFwd{ 0.0f, 1.0f, 0.0f };
        RwV3d fwd;
        RwV3dTransformVectors(&fwd, reinterpret_cast<const RwV3d*>(&localFwd), 1, RwFrameGetLTM(f));
        return *reinterpret_cast<CVector*>(&fwd);
    }
    /**
     * @brief ��ȡ������������
     */
    inline CVector VehicleWorldPos(CVehicle* v) { return v ? v->GetPosition() : CVector(); }
    /**
     * @brief ��ȡ�����ҷ�������
     */
    inline CVector VehicleRight(CVehicle* v) { return v ? v->GetRight() : CVector(1.0f, 0.0f, 0.0f); }
    /**
     * @brief ��ά���
     */
    inline float Dot(const CVector& a, const CVector& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

    inline float SignedDistanceToVehicleRightPlane(CVehicle* v, const CVector& p) {
        const CVector c = VehicleWorldPos(v);
        CVector r = VehicleRight(v);
        float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
        if (len > 1e-6f) { r.x /= len; r.y /= len; r.z /= len; }
        else { r = CVector(1.0f, 0.0f, 0.0f); }
        CVector diff{ p.x - c.x, p.y - c.y, p.z - c.z };
        return Dot(diff, r);
    }

    inline bool IsNearVehicleCenterPlane(CVehicle* v, const CVector& p, float epsilon = 0.02f) {
        return std::abs(SignedDistanceToVehicleRightPlane(v, p)) <= epsilon;
    }

    /// 计算 frame 的世界坐标相对于车辆的本地坐标偏移
    inline CVector ComputeLocalOffsetFromVehicle(CVehicle* v, RwFrame* f) {
        if (!v || !f) return CVector(0.0f, 0.0f, 0.0f);
        // ★ 不用 FrameWorldPos(LTM): Collect 发生在渲染前, LTM 可能尚未更新,
        //   手动沿父链构建世界矩阵, 保证初始缓存位置可靠
        //   (修复使用 taillights1/taillights2 等活帧的载具车灯不生成的问题)
        RwMatrix wm;
        BuildWorldMatrix(f, wm);
        CVector worldPos{ wm.pos.x, wm.pos.y, wm.pos.z };
        CVector vehPos = v->GetPosition();
        CVector diff{ worldPos.x - vehPos.x, worldPos.y - vehPos.y, worldPos.z - vehPos.z };

        CVector right = v->GetRight();
        CVector fwd = v->GetForward();
        CVector up = v->GetUp();

        CVector local;
        local.x = Dot(diff, right);
        local.y = Dot(diff, fwd);
        local.z = Dot(diff, up);
        return local;
    }

    /// 计算 frame 的世界前方向相对于车辆的本地方向
    inline CVector ComputeLocalForwardFromVehicle(CVehicle* v, RwFrame* f) {
        if (!v || !f) return CVector(0.0f, 1.0f, 0.0f);
        CVector worldFwd = FrameWorldForward(f);
        CVector right = v->GetRight();
        CVector fwd = v->GetForward();
        CVector up = v->GetUp();

        CVector local;
        local.x = Dot(worldFwd, right);
        local.y = Dot(worldFwd, fwd);
        local.z = Dot(worldFwd, up);
        return local;
    }

    /// 从缓存的本地偏移计算实时世界坐标
    inline CVector LocalOffsetToWorld(CVehicle* v, const CVector& localOff) {
        if (!v) return CVector(0.0f, 0.0f, 0.0f);
        CVector vehPos = v->GetPosition();
        CVector right = v->GetRight();
        CVector fwd = v->GetForward();
        CVector up = v->GetUp();

        CVector world;
        world.x = vehPos.x + localOff.x * right.x + localOff.y * fwd.x + localOff.z * up.x;
        world.y = vehPos.y + localOff.x * right.y + localOff.y * fwd.y + localOff.z * up.y;
        world.z = vehPos.z + localOff.x * right.z + localOff.y * fwd.z + localOff.z * up.z;
        return world;
    }

    /// 计算帧相对 clump root 的本地位置(与游戏的 m_avDummyPos 语义一致:
    /// 帧本地坐标沿父链向上变换, 到 root 为止, 不含 root 自身矩阵 —
    /// 收集时 root 矩阵可能尚未与实体矩阵同步, 不能当世界变换用)
    inline CVector ComputeLocalOffsetFromRoot(RwFrame* f) {
        if (!f) return CVector(0.0f, 0.0f, 0.0f);
        RwFrame* chain[64];
        int n = 0;
        for (RwFrame* x = f; x && n < 64; x = RwFrameGetParent(x))
            chain[n++] = x;
        if (n == 0) return CVector(0.0f, 0.0f, 0.0f);
        RwMatrix m;
        RwMatrixSetIdentity(&m);
        for (int i = 0; i < n - 1; ++i) {   // 跳过最顶层(root)
            RwMatrix tmp;
            RwMatrixMultiply(&tmp, &m, RwFrameGetMatrix(chain[i]));
            RwMatrixCopy(&m, &tmp);
        }
        return CVector(m.pos.x, m.pos.y, m.pos.z);
    }

    /// 从缓存的本地方向计算实时世界方向
    inline CVector LocalDirToWorld(CVehicle* v, const CVector& localDir) {
        if (!v) return CVector(0.0f, 1.0f, 0.0f);
        CVector right = v->GetRight();
        CVector fwd = v->GetForward();
        CVector up = v->GetUp();

        CVector world;
        world.x = localDir.x * right.x + localDir.y * fwd.x + localDir.z * up.x;
        world.y = localDir.x * right.y + localDir.y * fwd.y + localDir.z * up.y;
        world.z = localDir.x * right.z + localDir.y * fwd.z + localDir.z * up.z;
        return world;
    }

    /**
     * @brief ���㾵�񵽳�����"�Ҳ�"ƽ�棨ʵ�����ҶԳƵĵƹ⣩
     */
    inline CVector MirrorAcrossVehicleRightPlane(CVehicle* v, const CVector& p) {
        const CVector c = VehicleWorldPos(v);
        CVector r = VehicleRight(v);
        float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
        if (len > 1e-6f) { r.x /= len; r.y /= len; r.z /= len; }
        else { r = CVector(1.0f, 0.0f, 0.0f); }
        float d = SignedDistanceToVehicleRightPlane(v, p);
        return CVector{ p.x - 2.0f * d * r.x, p.y - 2.0f * d * r.y, p.z - 2.0f * d * r.z };
    }

    /**
     * @brief ��clump�в���vehtxd_XXX�ڵ㲢����txd����
     */
    inline std::string FindVehLightsTxdNameFromClump(RpClump* clump) {
        if (!clump) return {};
        std::string result;

        auto cb = [](RwFrame* frame, void* data)->RwFrame* {
            std::string* out = reinterpret_cast<std::string*>(data);
            if (!out->empty()) return frame;
            const char* nm = GetFrameNodeName(frame);
            if (!nm) return frame;
            constexpr const char* prefix = "vehtxd_";
            constexpr size_t prefixLen = 7;
            if (std::strncmp(nm, prefix, prefixLen) == 0 && std::strlen(nm) > prefixLen)
                *out = nm + prefixLen;
            return frame;
            };

        RwFrame* root = CClumpModelInfo::GetFrameFromName(clump, "root");
        if (!root) root = RpClumpGetFrame(clump);
        if (root) RwFrameForAllChildren(root, cb, &result);
        return result;
    }

    /**
 * @brief RwObject�ص���ͳ�ƿ���Ⱦatomic����������ʵ����ʾ������������
 */
    inline RwObject* CountRenderableObjectsCB(RwObject* obj, void* data) {
        int* pCount = reinterpret_cast<int*>(data);
        if (RwObjectGetType(obj) == rpATOMIC) {
            RpAtomic* a = reinterpret_cast<RpAtomic*>(obj);
            if (RpAtomicGetFlags(a) & rpATOMICRENDER) (*pCount)++;
        }
        return obj;
    }

    /**
 * @struct CountCtx
 * @brief ���ڵݹ��ų�ĳЩ֡ͳ����Ⱦԭ���ĸ���������
 */
    struct CountCtx {
        const std::vector<RwFrame*>* excludes;
        int* pCount;
    };


    /**
     * @brief ͳ����rootΪ���ڵ�������ڳ�excludes�����Ⱦatomic����
     * @param root ���ڵ�
     * @param excludes �ų�֡����
     * @return ����Ⱦ����
     */
    inline int CountRenderableAtomicsInSubtreeExcludingMany(RwFrame* root, const std::vector<RwFrame*>& excludes);

    /**
     * @brief ���ڵݹ�����ӽڵ�ͳ����Ⱦ�����Ļص�
     */
    inline RwFrame* CountChildrenRecursiveCB(RwFrame* child, void* data) {
        auto* ctx = reinterpret_cast<CountCtx*>(data);
        *ctx->pCount += CountRenderableAtomicsInSubtreeExcludingMany(child, *ctx->excludes);
        return child;
    }

    /**
     * @brief ͳ�����������п���Ⱦatomic�������ų�excludes��
     */
    inline int CountRenderableAtomicsInSubtreeExcludingMany(RwFrame* root, const std::vector<RwFrame*>& excludes) {
        if (!root) return 0;
        for (RwFrame* e : excludes) {
            if (root == e) return 0;
        }
        int count = 0;
        RwFrameForAllObjects(root, CountRenderableObjectsCB, &count);
        CountCtx ctx{ &excludes, &count };
        RwFrameForAllChildren(root, CountChildrenRecursiveCB, &ctx);
        return count;
    }

    /**
     * @brief ȷ�������ó�����ͼTXD slot������ texSwitchEnabled ��ǡ�
     * @param v ����ָ��
     * @param outTexSwitch ���Ƿ�Ӧ�ü���ͼ�滻
     * @return TXD slot������ʹ�÷���-1
     */
    inline int ResolveVehicleLightsTxdSlot(CVehicle* v, bool& outTexSwitch) {
        outTexSwitch=false;
        if(!v)return -1;
        bool isMvl=false;
        auto dict=MvlArchiveDictionary(v->m_nModelIndex,isMvl);
        if(isMvl) {
            LogMvlDictionary(v->m_nModelIndex,dict);
            outTexSwitch=dict && RwTexDictionaryFindNamedTexture(dict,"lights") && RwTexDictionaryFindNamedTexture(dict,"lightson");
            return -1;
        }
        // Step A: ������ vehtxd_ �������� -> ���� MVL ������, ���� VehLights/<name>.txd
        if (v->m_pRwClump) {
            RpClump* cl = reinterpret_cast<RpClump*>(v->m_pRwClump);
            std::string txdName = FindVehLightsTxdNameFromClump(cl);
            if (!txdName.empty()) {
                char txdPath[MAX_PATH];
                std::snprintf(txdPath, sizeof(txdPath), "VehLights/%s.txd", txdName.c_str());
                if (GetFileAttributesA(txdPath) != INVALID_FILE_ATTRIBUTES) {
                    int slot = CTxdStore::FindTxdSlot(txdName.c_str());
                    if (slot == -1) {
                        slot = CTxdStore::AddTxdSlot(txdName.c_str());
                        if (slot >= 0) {
                            CTxdStore::LoadTxd(slot, txdPath);
                            CTxdStore::AddRef(slot);
                        }
                    }
                    if (slot >= 0) {
                        outTexSwitch = true;
                        return slot;
                    }
                }
                return -1; // vehtxd_ ���������� txd ����
            }
        }

        outTexSwitch=HasVehicleLightsTextures(v->m_nModelIndex);
        int slot=-1;
        VehicleLightDictionary(v->m_nModelIndex,&slot);
        return slot;
    }

    /**
     * @brief ���ݵƽڵ������󶨲���dummy
     */
    inline RwFrame* FindBoundPartForDummy(CVehicle* v, RwFrame* dummy) {
        return v && dummy ? FindAncestorPart(dummy) : nullptr;
    }

    /**
     * @brief ע��ĳ���ƽڵ㵽ĳ������state group������ok/dam
     */
    inline void RegisterOkDamToPartStateGroups(CVehicle* v, RwFrame* part, RwFrame* dummy) {
        if (!v || !part || !dummy) return;
        auto& d = gData.Get(v);

        const char* nm = GetFrameNodeName(dummy);
        if (!nm) return;
        std::string_view name{ nm };
        std::string_view st = vehlight::ExtractStateSuffix(name);
        if (st.empty()) return;

        PartStateGroup* pg = nullptr;
        for (auto& g : d.partStateGroups) {
            if (g.part == part) { pg = &g; break; }
        }
        if (!pg) {
            d.partStateGroups.push_back(PartStateGroup{ part });
            pg = &d.partStateGroups.back();
        }

        if (st == vehlight::kState_ok)        pg->okGroup.push_back(dummy);
        else if (st == vehlight::kState_dam)  pg->damGroup.push_back(dummy);

        bool already = false;
        for (RwFrame* f : d.okDamControlled) {
            if (f == dummy) { already = true; break; }
        }
        if (!already)
            d.okDamControlled.push_back(dummy);
    }

    /**
     * @brief ��ʽע��ƽڵ㵽�������飬ok/dam�ֶ�ָ��
     */
    inline void RegisterOkDamToPartStateGroupsExplicit(CVehicle* v, RwFrame* part, RwFrame* node, bool isOk) {
        if (!v || !part || !node) return;
        auto& d = gData.Get(v);

        PartStateGroup* pg = nullptr;
        for (auto& g : d.partStateGroups) {
            if (g.part == part) { pg = &g; break; }
        }
        if (!pg) {
            d.partStateGroups.push_back(PartStateGroup{ part });
            pg = &d.partStateGroups.back();
        }

        if (isOk) pg->okGroup.push_back(node);
        else      pg->damGroup.push_back(node);

        bool already = false;
        for (RwFrame* f : d.okDamControlled) {
            if (f == node) { already = true; break; }
        }
        if (!already) d.okDamControlled.push_back(node);
    }

    /**
     * @brief ���ƽڵ��а󶨣����������л�&ע��ê��
     */



    /**
     * @brief �Զ���������frame�ڵ㣬���������׺���벿����
     */


    /**
     * @brief ���һ�������ڵ����������Ƿ��п���Ⱦatomics
     */
    inline bool PartSubtreeHasRenderable(CVehicle* v, RwFrame* part) {
        if (!v || !part) return true;
        auto& d = gData.Get(v);
        std::vector<RwFrame*> excludes;
        excludes.reserve(d.boundAnchors.size());
        for (auto& ba : d.boundAnchors)
            if (ba.part == part && ba.light) excludes.push_back(ba.light);
        int renderables = CountRenderableAtomicsInSubtreeExcludingMany(part, excludes);
        return renderables > 0;
    }

    /**
     * @brief �жϵƽڵ�󶨵Ĳ������ܷ�������ʾcorona
     */
    inline bool ShouldDrawCoronaForDummy(CVehicle* v, RwFrame* dummy) {
        if (!v || !dummy) return false;
        RwFrame* part = FindBoundPartForDummy(v, dummy);
        if (!part) return true;
        return PartSubtreeHasRenderable(v, part);
    }

    /**
     * @brief ����֡��������children�Ŀ���Ⱦ��
     * @param root ���ڵ�
     * @param show ��ʾ/����
     */
    inline void SetSubtreeRenderable(RwFrame* root, bool show) {
        if (!root) return;
        RwFrameForAllObjects(root, [](RwObject* obj, void* data)->RwObject* {
            bool showFlag = *reinterpret_cast<bool*>(data);
            if (RwObjectGetType(obj) == rpATOMIC) {
                RpAtomic* a = reinterpret_cast<RpAtomic*>(obj);
                int flags = RpAtomicGetFlags(a);
                if (showFlag) flags |= rpATOMICRENDER; else flags &= ~rpATOMICRENDER;
                RpAtomicSetFlags(a, flags);
            }
            return obj;
            }, &show);
        RwFrameForAllChildren(root, [](RwFrame* child, void* data)->RwFrame* {
            SetSubtreeRenderable(child, *reinterpret_cast<bool*>(data));
            return child;
            }, &show);
    }

    /**
     * @brief ����֡�Ƿ�ǰ����Ϊok/dam���Ƶ�Ŀ��
     */
    inline bool IsOkDamControlled(CVehicle* v, RwFrame* f) {
        if (!v || !f) return false;
        auto& d = gData.Get(v);
        for (RwFrame* x : d.okDamControlled) {
            if (x == f) return true;
        }
        return false;
    }


    /**
     * @brief �Զ�������base����Ӧ��dummy��������׺��״̬��������������ϣ�
     * @tparam N ���鳤��
     * @param bases base�ַ�������
     * @return ���ҵ��򷵻�ָ�룬���򷵻�nullptr
     */
    template <size_t N>
    inline RwFrame* FindDummyWithBindingAny(CVehicle* v, const std::array<std::string_view, N>& bases) {
        if (!v || !v->m_pRwClump) return nullptr;
        for (auto base : bases) {
            for (auto state : { std::string_view{}, kState_ok, kState_dam }) {
                const auto name = std::string(base) + std::string(state);
                if (auto frame = CClumpModelInfo::GetFrameFromName(v->m_pRwClump, name.c_str())) return frame;
            }
        }
        return nullptr;
    }

    /**
     * @brief ��ָ���������꣨���򣩴���Ⱦcorona����Դ
     */
    inline void DrawCoronaAtWorldPosTyped(
        CVehicle* v, const CVector& wPosBase, RwFrame* orientFrame, unsigned int id, const CRGBA& col,
        float size, float intensity, int coronaType, float /*pointRadius*/, int /*pointType*/, LightDummyType type
    )
    {
        (void)v; (void)wPosBase; (void)orientFrame; (void)id; (void)col;
        (void)size; (void)intensity; (void)coronaType; (void)type;
    }


    /**
     * @brief ��frame�ڵ�λ����Ⱦcorona
     */
    inline void DrawCoronaAtFrameTyped(
        CVehicle* v, RwFrame* f, unsigned int id, const CRGBA& col,
        float size, float intensity, int coronaType, float pointRadius, int pointType,
        LightDummyType type)
    {
        if (!v || !f) return;
        DrawCoronaAtWorldPosTyped(v, FrameWorldPos(f), f, id, col, size, intensity, coronaType, pointRadius, pointType, type);
    }

    /**
     * @brief ������ⰴ���Ƿ�ձ����£���̬״̬����frame�ڽ�����һ�Σ�
     */
    static bool KeyPressedOnce(int vk) {
        static bool state[256]{};
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (down && !state[vk]) { state[vk] = true; return true; }
        if (!down) state[vk] = false;
        return false;
    }
    /**
     * @brief ����Ƿ�ͬʱ����S��W(����ɲ��/����ĳЩ�ƹ�ģ��)
     */
    static bool IsPlayerSWPressed() {
        return (GetAsyncKeyState('S') & 0x8000) && (GetAsyncKeyState('W') & 0x8000);
    }

    /**
     * @brief �ж�ĳ���Ƿ�λ�ڳ����Ҳ�
     */
    inline bool IsRightOfVehicle(CVehicle* v, const CVector& p) {
        return SignedDistanceToVehicleRightPlane(v, p) > 0.0f;
    }

    /**
     * @brief �������ҶԳƣ����񣩵ƹ�
     */
    inline void DrawMirroredFromDummy(
        CVehicle* v, RwFrame* dummy,
        unsigned int idLeft, unsigned int idRight,
        const CRGBA& col, float size, float intensity, int coronaType,
        LightDummyType type)
    {
        if (!v || !dummy) return;

        const CVector base = FrameWorldPos(dummy);
        if (IsNearVehicleCenterPlane(v, base)) {
            DrawCoronaAtWorldPosTyped(v, base, dummy, idLeft, col, size, intensity, coronaType, 4.0f, 0, type);
            return;
        }
        const CVector mirror = MirrorAcrossVehicleRightPlane(v, base);
        const bool    baseIsRight = IsRightOfVehicle(v, base);

        const CVector posLeft = baseIsRight ? mirror : base;
        const CVector posRight = baseIsRight ? base : mirror;

        DrawCoronaAtWorldPosTyped(v, posLeft, dummy, idLeft, col, size, intensity, coronaType, 4.0f, 0, type);
        DrawCoronaAtWorldPosTyped(v, posRight, dummy, idRight, col, size, intensity, coronaType, 4.0f, 0, type);
    }


    /**
     * @brief ��dummyλ����Ⱦ��Ӧת��Ƶ�����״̬
     */
    inline void DrawIndicatorsFromDummy(
        CVehicle* v, RwFrame* dummy,
        unsigned int idLeft, unsigned int idRight,
        bool leftOn, bool rightOn, float cameraLOD,
        LightDummyType type)
    {
        if (!v || !dummy) return;

        const CRGBA amber{ 255,200,20,128 };
        const float size = 0.22f;
        const float intensity = 50.0f * cameraLOD;

        const CVector base = FrameWorldPos(dummy);
        if (IsNearVehicleCenterPlane(v, base)) {
            if (leftOn || rightOn)
                DrawCoronaAtWorldPosTyped(v, base, dummy, leftOn ? idLeft : idRight, amber, size, intensity, 1, 4.0f, 0, type);
            return;
        }
        const CVector mirror = MirrorAcrossVehicleRightPlane(v, base);
        const bool    baseIsRight = IsRightOfVehicle(v, base);

        const CVector posLeft = baseIsRight ? mirror : base;
        const CVector posRight = baseIsRight ? base : mirror;

        if (leftOn)
            DrawCoronaAtWorldPosTyped(v, posLeft, dummy, idLeft, amber, size, intensity, 1, 4.0f, 0, type);
        if (rightOn)
            DrawCoronaAtWorldPosTyped(v, posRight, dummy, idRight, amber, size, intensity, 1, 4.0f, 0, type);
    }

    /**
     * @brief ��Ⱦheadlights2���;����ƣ�ָ��dummy���������ض�����
     */
    inline void DrawHeadlights2Mirrored(CVehicle* v, RwFrame* dummy, float cameraLOD) {
        if (!v || !dummy) return;
        const CRGBA col{ 255,255,255,128 };
        const float size = 0.45f;
        const float intensity = 50.0f * cameraLOD;
        const CVector base = FrameWorldPos(dummy);
        const CVector mirror = MirrorAcrossVehicleRightPlane(v, base);
        const bool    baseIsRight = IsRightOfVehicle(v, base);
        const CVector posLeft = baseIsRight ? mirror : base;
        const CVector posRight = baseIsRight ? base : mirror;
        DrawCoronaAtWorldPosTyped(v, posLeft, dummy, 3620, col, size, intensity, 1, 4.0f, 0, LightDummyType::FrontHeadlights2);
        DrawCoronaAtWorldPosTyped(v, posRight, dummy, 3622, col, size, intensity, 1, 4.0f, 0, LightDummyType::FrontHeadlights2);
    }

    /**
     * @brief ��Ⱦheadlights1���;����ƣ�ָ��dummy��
     */
    inline void DrawHeadlights1Mirrored(CVehicle* v, RwFrame* dummy, float cameraLOD) {
        if (!v || !dummy) return;
        const CRGBA col{ 255,255,255,128 };
        const float size = 0.45f;
        const float intensity = 50.0f * cameraLOD;
        const CVector base = FrameWorldPos(dummy);
        const CVector mirror = MirrorAcrossVehicleRightPlane(v, base);
        const bool    baseIsRight = IsRightOfVehicle(v, base);
        const CVector posLeft = baseIsRight ? mirror : base;
        const CVector posRight = baseIsRight ? base : mirror;
        DrawCoronaAtWorldPosTyped(v, posLeft, dummy, 3624, col, size, intensity, 1, 4.0f, 0, LightDummyType::FrontHeadlights2);
        DrawCoronaAtWorldPosTyped(v, posRight, dummy, 3626, col, size, intensity, 1, 4.0f, 0, LightDummyType::FrontHeadlights2);
    }


    /**
     * @brief �ռ�����base��ƥ���frame�ڵ㵽������飬������ê��/״̬����
     */
    template <size_t N>
    static void CollectAllFramesWithAnyBase(
        CVehicle* v, const std::array<std::string_view,N>& bases,
        std::vector<RwFrame*>& out, VehicleLightData& d
    ) {
        if (!v || !v->m_pRwClump) return;
        auto visit=[&](auto&& self,RwFrame* frame,int depth)->void {
            if (!frame || depth>=64) return;
            const char* raw=GetFrameNodeName(frame);
            if (raw) {
                auto name=StripState(raw);
                bool matches=false;
                for (auto base:bases) if (name==base) {matches=true;break;}
                if (matches && std::find(out.begin(),out.end(),frame)==out.end()) {
                    out.push_back(frame);
                    if (auto part=FindAncestorPart(frame)) {
                        bool found=false;
                        for (const auto& anchor:d.boundAnchors) if(anchor.light==frame) {found=true;break;}
                        if (!found) {
                            d.boundAnchors.push_back(BoundAnchor{frame,part,true});
                            d.boundBySuffix.push_back(frame);
                            RegisterOkDamToPartStateGroupsExplicit(v,part,frame,ExtractStateSuffix(raw)!=kState_dam);
                        }
                    }
                }
            }
            for (auto child=frame->child;child;child=child->next) self(self,child,depth+1);
        };
        visit(visit,RpClumpGetFrame(v->m_pRwClump),0);
    }

    /**
     * @brief 递归把子树内所有 atomic 的材质贴图设为 tex
     *        (dummy frame 下的 mesh 可能挂在子帧上, 必须递归)
     */
    inline void ApplyTexSubtreeRec(RwFrame* f, RwTexture* tex) {
        if (!f || !tex) return;
        RwFrameForAllObjects(f, [](RwObject* obj, void* data)->RwObject* {
            if (RwObjectGetType(obj) == rpATOMIC) {
                RpAtomic* atomic = reinterpret_cast<RpAtomic*>(obj);
                RpGeometry* geo = vehmaterial::PrivateGeometry(atomic);
                if (geo) for (int i = 0; i < RpGeometryGetNumMaterials(geo); ++i)
                    RpMaterialSetTexture(RpGeometryGetMaterial(geo, i), (RwTexture*)data);
            }
            return obj;
            }, tex);
        RwFrameForAllChildren(f, [](RwFrame* child, void* data)->RwFrame* {
            ApplyTexSubtreeRec(child, reinterpret_cast<RwTexture*>(data));
            return child;
            }, tex);
    }

    /**
     * @brief ��ָ��֡������atomic����Ĳ�����ͼ�滻Ϊ"on"/"off"�汾
     */
    inline void ApplyTex(CVehicle* v, RwFrame* f, bool on, const char* texOn = nullptr, const char* texOff = nullptr) {
        if (!v || !f) return;
        auto& d = gData.Get(v);
        if (!d.texSwitchEnabled) return;

        int modelId = v->m_nModelIndex;

        const char* texName = on ? (texOn ? texOn : vehlight::kTexLightsOn.data())
            : (texOff ? texOff : vehlight::kTexLightsOff.data());

        if (RwTexture* tex = AcquireVehicleLightTexture(modelId, texName, d.mvlTxdSlot)) {
            ApplyTexSubtreeRec(f, tex);   // ★ 递归子树(dummy → mesh 子帧 → 几何体)
            RwTextureDestroy(tex);
        }

        // No global current-TXD state was changed.
    }

    inline void ApplyTaxiTex(CVehicle* v, const TaxiLightNode& node, bool on) {
        if (!node.sign) {
            ApplyTex(v, node.frame, on);
            return;
        }
        auto& data = gData.Get(v);
        if (!data.texSwitchEnabled) return;
        auto* geometry = RpAtomicGetGeometry(node.sign);
        if (!geometry || RpGeometryGetNumMaterials(geometry) != 1) return;
        auto* current = RpMaterialGetTexture(RpGeometryGetMaterial(geometry, 0));
        if (!current) return;
        const char* offName = kTaxiExtraOff[node.extra - 1];
        const char* onName = kTaxiExtraOn[node.extra - 1];
        const char* name = RwTextureGetName(current);
        const char* desired = on ? onName : offName;
        if (std::strcmp(name, desired) == 0) return;
        if (std::strcmp(name, on ? offName : onName) != 0) return;
        if (RwTexture* texture = AcquireVehicleLightTexture(v->m_nModelIndex, desired, data.mvlTxdSlot)) {
            // These two extra meshes retain native extra names. The exact paired
            // texture alias above identifies their materials after MVL cloning.
            if (auto* privateGeometry = vehmaterial::PrivateGeometry(node.sign, true))
                RpMaterialSetTexture(RpGeometryGetMaterial(privateGeometry, 0), texture);
            RwTextureDestroy(texture);
        }
    }

    /**
 * @brief Ӧ���ڳ����������ͼ�滻��ݹ�
 */
    inline void ApplyTexToPlateChain(CVehicle* v, RwFrame* carplateFrame, bool on) {
        if (!v || !carplateFrame) return;

        auto& d = gData.Get(v);
        if (!d.texSwitchEnabled) return;

        int modelId = v->m_nModelIndex;

        const char* wantTexName = on ? vehlight::kTexLightsOn.data() : vehlight::kTexLightsOff.data();
        RwTexture* newTex = AcquireVehicleLightTexture(modelId, wantTexName, d.mvlTxdSlot);
        if (!newTex) return;
        // A suffix binding controls transforms only. The owning bumper/root is
        // not part of the plate material subtree and must retain its paint materials.
        ApplyTexSubtreeRec(carplateFrame, newTex);
        RwTextureDestroy(newTex);
        // No global current-TXD state was changed.
    }

} // namespace vehlight
