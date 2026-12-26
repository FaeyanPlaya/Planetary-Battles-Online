// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include <new>
#include <cstdint>
#include <cstring>
#include <float.h>
#include "SimProfile.hpp"
#include "TickProgress.hpp"
#include <algorithm>
#include <filesystem>

#include "MatrixObject.hpp"
#include "MapDraw.hpp"
#include "MatrixObjectBuilding.hpp"
#include "MatrixObjectRobot.hpp"
#include "MatrixShadowManager.hpp"
#include "MatrixFlyer.hpp"
#include "MatrixRenderPipeline.hpp"
#include "ShadowStencil.hpp"
#include "MatrixRobot.hpp"
#include "BattleSnapshotRobot.hpp"
#include "ModHooks.hpp"

#include "Effects/MatrixEffectElevatorField.hpp"
#include "Effects/MatrixEffectSmokeAndFire.hpp"
#include "Effects/MatrixEffectExplosion.hpp"

#include "CFile.hpp"
#include "Mods.hpp"
#include "MatrixLogic.hpp"
#include "random.hpp"

////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////
CMatrixRobot::CMatrixRobot() : CMatrixMapStatic(), m_Animation(ANIMATION_OFF), m_Name{L"ROBOT"} {
    DTRACE();
    m_Core->m_Type = OBJECT_TYPE_ROBOTAI;

    m_ShadowProj = NULL;

    m_PosX = m_PosY = 0.0f;

    m_Side = 0;
    SetBase(nullptr);
    m_HitPoint = m_HitPointMax = m_MaxHitPointInversed = 0.0f;

    m_UnitCnt = 0;
    ZeroMemory(m_Unit, sizeof(m_Unit));

    m_CurrState = ROBOT_IN_SPAWN;

    m_ShadowType = SHADOW_STENCIL;
    m_ShadowSize = 128;

    m_Velocity = D3DXVECTOR3(0, 0, 0);
    m_Forward = D3DXVECTOR3(0, 0, 0);
    m_HullForward = D3DXVECTOR3(0, 0, 0);

    m_HullRotAngle = 0;

    m_Speed = 0;
    m_RotSpeed = 0;
    m_FallingSpeed = 0;

    m_defHitPoint = 0;

    m_PB.Modify(1000000, 0, PB_ROBOT_WIDTH, 1);

    memset(&m_ChassisData, 0, sizeof(m_ChassisData));

    m_CalcBoundsLastTime = -101;
    m_ShowHitpointTime = 0;

    m_MiniMapFlashTime = 0;
}

CMatrixRobot::~CMatrixRobot() {
    DTRACE();
    UnitClear();
    if (m_ShadowProj) {
        HDelete(CVOShadowProj, m_ShadowProj, g_MatrixHeap);
        m_ShadowProj = NULL;
    }
    if (m_DecorShadow)
        HDelete(CVOShadowStencil, m_DecorShadow, g_MatrixHeap);
    if (m_DecorHead)
        UnloadObject(m_DecorHead, g_MatrixHeap);
    for (SWeaponRepairData *glow : m_DecorGlow)
        if (glow)
            glow->Release();
}

void CMatrixRobot::DecorHeadPlace(const D3DXVECTOR3 &top) {
    m_DecorTop = top;
    m_DecorTopSet = true;
    if (!m_DecorHead) {
        // A reinforcement's self-repair comes after its first matrices: asked until the robot has it.
        if (m_DecorHeadTried || IsInterfaceDraw() || !IsRobot() || AsRobot()->m_SelfRepair <= 0)
            return;
        m_DecorHeadTried = true;
        // The head's model and texture: SelfRepairHead= and SelfRepairHeadTexture= of the reinforcements' data (a
        // battle mod's: Help from above's).
        CBlockPar *templates = ReinforcementTemplates();
        const std::wstring model = templates->ParGetNE(L"SelfRepairHead");
        const std::wstring texture = templates->ParGetNE(L"SelfRepairHeadTexture");
        std::error_code error;
        std::wstring texture_file;
        // (A mod's data naming a texture that is not there: no head, not a battle ended by the missing file.)
        if (model.empty() || texture.empty() || !std::filesystem::is_regular_file(model, error) ||
            !CFile::FileExist(texture_file, texture.c_str(), CacheExtsTex))
            return;
        // The same texture for every side: the head's own, not recoloured as the units' (owner's choice).
        m_DecorHead = LoadObject(model.c_str(), g_MatrixHeap, true, texture.c_str());
        m_DecorHead->SetAnimByName(ANIMATION_NAME_IDLE);
        for (int k = 0; k < 2; ++k)
            if (m_DecorHead->GetMatrixById(10 + 2 * k) && m_DecorHead->GetMatrixById(11 + 2 * k))
                m_DecorGlow[k] = SWeaponRepairData::Allocate(1.6f, 2.6f, 2.4f, 0.8f);
        RChange(MR_ShadowStencil);
    }
    // Turned as the hull, as a head is (RNeed).
    D3DXMATRIX m;
    D3DXMatrixIdentity(&m);
    D3DXVECTOR3 th;
    D3DXVec3TransformNormal(&th, &m_HullForward, &m_Core->m_IMatrix);
    m._21 = th.x;
    m._22 = th.y;
    m._11 = th.y;
    m._12 = -th.x;
    *(D3DXVECTOR3 *)&m._41 = top;
    m_DecorHeadMatrix = m * m_Core->m_Matrix;
    for (int k = 0; k < 2; ++k) {
        if (!m_DecorGlow[k])
            continue;
        D3DXVECTOR3 p0, p1;
        D3DXVec3TransformCoord(&p0, (const D3DXVECTOR3 *)&m_DecorHead->GetMatrixById(10 + 2 * k)->_41, &m_DecorHeadMatrix);
        D3DXVec3TransformCoord(&p1, (const D3DXVECTOR3 *)&m_DecorHead->GetMatrixById(11 + 2 * k)->_41, &m_DecorHeadMatrix);
        m_DecorGlow[k]->Set(p0, p1);
    }
}

void CMatrixRobot::DecorHeadBreak(bool onair) {
    for (SWeaponRepairData *&glow : m_DecorGlow) {
        if (glow)
            glow->Release();
        glow = nullptr;
    }
    if (m_DecorShadow) {
        HDelete(CVOShadowStencil, m_DecorShadow, g_MatrixHeap);
        m_DecorShadow = nullptr;
    }
    if (!m_DecorHead)
        return;
    random::CosmeticScope cosmetic;
    float last = 0;
    for (int i = 0; i < m_UnitCnt; ++i)
        last = std::max(last, m_Unit[i].u1.s2.m_TTL);
    m_DecorTTL = std::min(FRND(3000) + 2000, last);
    m_DecorAge = 0;
    // Turned about its middle, as the units are.
    const D3DXVECTOR3 &mid = m_DecorHead->VO()->GetFrameGeoCenter(m_DecorHead->GetVOFrame());
    D3DXVec3TransformCoord(&m_DecorPos, &mid, &m_DecorHeadMatrix);
    D3DXMATRIX to_mid;
    D3DXMatrixTranslation(&to_mid, -mid.x, -mid.y, -mid.z);
    m_DecorBase = m_DecorHeadMatrix;
    m_DecorBase._41 = m_DecorBase._42 = m_DecorBase._43 = 0;
    m_DecorBase = to_mid * m_DecorBase;
    m_DecorSpin = D3DXVECTOR3(FSRND(0.005f), FSRND(0.005f), FSRND(0.005f));
    m_DecorVelocity = D3DXVECTOR3(FSRND(0.08f), FSRND(0.08f), onair ? FSRND(0.1f) : 0.1f);
    CMatrixEffect::CreateSmoke(&m_DecorSmoke, m_DecorPos, m_DecorTTL + 100000, 1600, 80, 0xCF303030, false,
                               1.0f / 30.0f);
}

void CMatrixRobot::DecorSmokeEnd() {
    if (m_DecorSmoke.effect) {
        ((CMatrixEffectSmoke *)m_DecorSmoke.effect)->SetTTL(1000);
        m_DecorSmoke.Unconnect();
    }
}

void CMatrixRobot::DecorHeadTakt(float ms) {
    if (m_DecorTTL <= 0)
        return;
    m_DecorTTL -= ms;
    if (m_DecorTTL <= 0) {
        CMatrixEffect::CreateExplosion(m_DecorPos + D3DXVECTOR3(0, 0, 10), ExplosionRobotBoomSmall, true);
        DecorSmokeEnd();
        return;
    }
    m_DecorAge += ms;
    if (!IS_ZERO_VECTOR(m_DecorVelocity)) {
        m_DecorVelocity.z -= 0.0002f * ms;
        m_DecorPos += m_DecorVelocity * ms;
        // Only the ground and the water stop it.
        const float z = g_MatrixMap->GetZ(m_DecorPos.x, m_DecorPos.y);
        if (z < WATER_LEVEL && m_DecorPos.z <= WATER_LEVEL) {
            m_DecorTTL = 0;
            CMatrixEffect::CreateKonusSplash(
                    D3DXVECTOR3(m_DecorPos.x, m_DecorPos.y, WATER_LEVEL), D3DXVECTOR3(0, 0, 1), 10, 5, 0, 1000, true,
                    (CTextureManaged *)g_Cache->Get(CacheClass::TextureManaged, TEXTURE_PATH_SPLASH));
            DecorSmokeEnd();
            return;
        }
        if (m_DecorPos.z <= z) {
            m_DecorPos.z = z;
            m_DecorVelocity = D3DXVECTOR3(0, 0, 0);
        }
        if (m_DecorSmoke.effect)
            ((CMatrixEffectSmoke *)m_DecorSmoke.effect)->SetPos(m_DecorPos);
    }
    D3DXMATRIX spin;
    D3DXMatrixRotationYawPitchRoll(&spin, m_DecorSpin.x * m_DecorAge, m_DecorSpin.y * m_DecorAge,
                                   m_DecorSpin.z * m_DecorAge);
    m_DecorHeadMatrix = m_DecorBase * spin;
    m_DecorHeadMatrix._41 += m_DecorPos.x;
    m_DecorHeadMatrix._42 += m_DecorPos.y;
    m_DecorHeadMatrix._43 += m_DecorPos.z;
}

void CMatrixRobot::UnitInsert(int beforeunit, ERobotUnitType type, ERobotUnitKind kind) {
    DTRACE();
    ASSERT(m_UnitCnt < MR_MAXUNIT);
    ASSERT(beforeunit >= 0 && beforeunit <= m_UnitCnt);

    if (beforeunit < m_UnitCnt)
        MoveMemory(m_Unit + beforeunit + 1, m_Unit + beforeunit, (m_UnitCnt - beforeunit) * sizeof(SMatrixRobotUnit));
    ZeroMemory(m_Unit + beforeunit, sizeof(SMatrixRobotUnit));

    m_UnitCnt++;

    m_Unit[beforeunit].m_Type = type;
    m_Unit[beforeunit].u1.s1.m_Kind = kind;
    D3DXMatrixIdentity(&m_Unit[beforeunit].m_Matrix);

    m_Unit[beforeunit].u1.s1.m_NextAnimTime = (float)g_MatrixMap->GetTime();

    RChange(MR_ShadowStencil | MR_ShadowProjGeom | MR_ShadowProjTex);

    if (type == MRT_CHASSIS) {
        if (kind == RUK_CHASSIS_ANTIGRAVITY) {
            m_ChassisData.u1.s1.m_LStream = CMatrixEffect::CreateFireStream(D3DXVECTOR3(0, 0, 0), D3DXVECTOR3(10, 0, 0));
            m_ChassisData.u1.s1.m_RStream = CMatrixEffect::CreateFireStream(D3DXVECTOR3(0, 0, 0), D3DXVECTOR3(10, 0, 0));
            m_ChassisData.u1.s1.m_StreamLen = 10;
        }
        else if (kind == RUK_CHASSIS_HOVERCRAFT) {
            // The previous chassis may have stored stream pointers in this union.
            m_ChassisData.u1.s2.m_DustCount = 0;
        }
        else if (kind == RUK_CHASSIS_TRACK || kind == RUK_CHASSIS_WHEEL) {
            m_ChassisData.u1.s3.m_LastSolePos = D3DXVECTOR3(0, 0, 0);
        }
    }
}

void CMatrixRobot::WeaponInsert(int beforeunit, ERobotUnitType type, ERobotUnitKind kind, int hullno, int pilon) {
    DTRACE();

    ASSERT(m_UnitCnt < MR_MAXUNIT);
    ASSERT(beforeunit >= 0 && beforeunit <= m_UnitCnt);

    if (beforeunit < m_UnitCnt)
        MoveMemory(m_Unit + beforeunit + 1, m_Unit + beforeunit, (m_UnitCnt - beforeunit) * sizeof(SMatrixRobotUnit));
    ZeroMemory(m_Unit + beforeunit, sizeof(SMatrixRobotUnit));

    m_UnitCnt++;

    m_Unit[beforeunit].m_Type = type;
    m_Unit[beforeunit].u1.s1.m_Kind = kind;

    int fis_pilon = pilon;
    int pilon_ost = pilon;
    int weapon_num = g_MatrixMap->m_RobotWeaponMatrix[hullno - 1].cnt;

    if (1 /*kind != 5 && kind != 7*/) {
        if (!(g_MatrixMap->m_RobotWeaponMatrix[hullno - 1].list[pilon - 1].access_invert & (1 << (kind - 1)))) {
            int t;
            for (t = 0; t < weapon_num && pilon_ost > 0; t++) {
                if ((g_MatrixMap->m_RobotWeaponMatrix[hullno - 1].list[t].access_invert & (1 << (kind - 1)))) {
                    pilon_ost--;
                }
            }

            fis_pilon = t;
        }
    }

    m_Unit[beforeunit].u1.s1.m_LinkMatrix = g_MatrixMap->m_RobotWeaponMatrix[hullno - 1].list[fis_pilon - 1].id;
    m_Unit[beforeunit].u1.s1.m_Slot = pilon;
    m_Unit[beforeunit].u1.s1.m_Invert =
            (g_MatrixMap->m_RobotWeaponMatrix[hullno - 1].list[fis_pilon - 1].access_invert & SETBIT(31)) != 0;

    D3DXMatrixIdentity(&m_Unit[beforeunit].m_Matrix);

    m_Unit[beforeunit].u1.s1.m_NextAnimTime = (float)g_MatrixMap->GetTime();

    RChange(MR_ShadowStencil | MR_ShadowProjTex);
}

void CMatrixRobot::UnitDelete(int nounit) {
    DTRACE();
    ASSERT(nounit >= 0 && nounit < m_UnitCnt);

    if (m_CurrState != ROBOT_DIP && m_Unit[nounit].u1.s1.m_Kind == RUK_CHASSIS_ANTIGRAVITY &&
        m_Unit[nounit].m_Type == MRT_CHASSIS) {
        m_ChassisData.u1.s1.m_LStream->Release();
        m_ChassisData.u1.s1.m_RStream->Release();
    }

    if (m_Unit[nounit].m_Graph) {
        UnloadObject(m_Unit[nounit].m_Graph, g_MatrixHeap);
        m_Unit[nounit].m_Graph = NULL;
    }
    if (m_CurrState == ROBOT_DIP) {
        if (m_Unit[nounit].Smoke().effect) {
            ((CMatrixEffectSmoke *)m_Unit[nounit].Smoke().effect)->SetTTL(1000);
            m_Unit[nounit].Smoke().Unconnect();
        }
    }
    else {
        if (m_Unit[nounit].u1.s1.m_WeaponRepairData) {
            m_Unit[nounit].u1.s1.m_WeaponRepairData->Release();
            m_Unit[nounit].u1.s1.m_WeaponRepairData = NULL;
        }
        if (m_Unit[nounit].u1.s1.m_ShadowStencil) {
            HDelete(CVOShadowStencil, m_Unit[nounit].u1.s1.m_ShadowStencil, g_MatrixHeap);
            m_Unit[nounit].u1.s1.m_ShadowStencil = NULL;
        }
    }

    if (nounit < (m_UnitCnt - 1))
        memcpy(m_Unit + nounit, m_Unit + nounit + 1, (m_UnitCnt - 1 - nounit) * sizeof(SMatrixRobotUnit));
    m_UnitCnt--;
    memset(m_Unit + m_UnitCnt, 0, sizeof(SMatrixRobotUnit));
    if (m_CurrState == ROBOT_DIP) {
        while (nounit < m_UnitCnt) {
            m_Unit[nounit].Smoke().Rebase();
            ++nounit;
        }
    }

    RChange(MR_ShadowStencil | MR_ShadowProjGeom | MR_ShadowProjTex);
}

void CMatrixRobot::UnitClear(void) {
    DTRACE();

    while (m_UnitCnt)
        UnitDelete(m_UnitCnt - 1);

    RChange(MR_ShadowStencil | MR_ShadowProjGeom | MR_ShadowProjTex);
}

void CMatrixRobot::BoundGet(D3DXVECTOR3 &bmin, D3DXVECTOR3 &bmax) {
    DTRACE();
    bmin = D3DXVECTOR3(1e30f, 1e30f, 1e30f);
    bmax = D3DXVECTOR3(-1e30f, -1e30f, -1e30f);

    D3DXVECTOR3 tmin;
    D3DXVECTOR3 tmax;
    D3DXVECTOR3 v[8];

    for (int i = 0; i < m_UnitCnt; i++) {
        m_Unit[i].m_Graph->GetBound(tmin, tmax);

        v[0] = D3DXVECTOR3(tmin.x, tmin.y, tmin.z);
        v[1] = D3DXVECTOR3(tmax.x, tmin.y, tmin.z);
        v[2] = D3DXVECTOR3(tmax.x, tmax.y, tmin.z);
        v[3] = D3DXVECTOR3(tmin.x, tmax.y, tmin.z);
        v[4] = D3DXVECTOR3(tmin.x, tmin.y, tmax.z);
        v[5] = D3DXVECTOR3(tmax.x, tmin.y, tmax.z);
        v[6] = D3DXVECTOR3(tmax.x, tmax.y, tmax.z);
        v[7] = D3DXVECTOR3(tmin.x, tmax.y, tmax.z);

        for (int u = 0; u < 8; u++) {
            D3DXVec3TransformCoord(&(v[u]), &(v[u]), &(m_Unit[i].m_Matrix));
            bmin.x = std::min(bmin.x, v[u].x);
            bmin.y = std::min(bmin.y, v[u].y);
            bmin.z = std::min(bmin.z, v[u].z);
            bmax.x = std::max(bmax.x, v[u].x);
            bmax.y = std::max(bmax.y, v[u].y);
            bmax.z = std::max(bmax.z, v[u].z);
        }
    }
}

void CMatrixRobot::WeaponSelectMatrix(void) {
    DTRACE();

    int i;
    for (i = 0; i < m_UnitCnt; i++) {
        if (m_Unit[i].m_Type == MRT_ARMOR)
            break;
    }
    if (i >= m_UnitCnt)
        return;

    int hullno = m_Unit[i].u1.s1.m_Kind - 1;
    bool maccess[MR_MAXUNIT];
    for (i = 0; i < MR_MAXUNIT; i++)
        maccess[i] = true;
    for (i = 0; i < m_UnitCnt; i++) {
        if (m_Unit[i].m_Type != MRT_WEAPON)
            continue;
        int t;
        for (t = 0; t < g_MatrixMap->m_RobotWeaponMatrix[hullno].cnt; t++) {
            if (!maccess[t])
                continue;
            if (!(g_MatrixMap->m_RobotWeaponMatrix[hullno].list[t].access_invert & (1 << (m_Unit[i].u1.s1.m_Kind - 1))))
                continue;
            maccess[t] = false;
            break;
        }
        if (t >= g_MatrixMap->m_RobotWeaponMatrix[hullno].cnt)
            ERROR_E;
        m_Unit[i].u1.s1.m_LinkMatrix = g_MatrixMap->m_RobotWeaponMatrix[hullno].list[t].id;
        m_Unit[i].u1.s1.m_Invert = (g_MatrixMap->m_RobotWeaponMatrix[hullno].list[t].access_invert & SETBIT(31)) != 0;
    }
}

float CMatrixRobot::GetChassisHeight(void) const {
    const D3DXMATRIX *tm = m_Unit[0].m_Graph->GetMatrixById(1);
    return tm->_43;
}

float CMatrixRobot::Z_From_Pos(void) {
    float roboz = g_MatrixMap->GetZ(m_PosX, m_PosY);
    if (roboz < WATER_LEVEL) {
        SETFLAG(m_ObjectState, ROBOT_FLAG_ONWATER);
        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_HOVERCRAFT || m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_ANTIGRAVITY)
            roboz = WATER_LEVEL;

        if (roboz < WATER_LEVEL - 100) {
            // утонула? :(
            MustDie();
        }
    }
    else {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_ONWATER);
    }
    return roboz;
}

namespace {
// Cache pure D3DX operations only. Never skip pose updates, animation, weapon
// callbacks or terrain sampling. A slot collision only forces recomputation.
struct RobotTransformCache {
    struct Entry {
        D3DXMATRIX local, parent, world, inverse;
        unsigned mode;
        bool mirrored;
        bool valid;
    };
    Entry entries[1024]{};
    struct Chassis {
        D3DXMATRIX world, inverse;
        unsigned mode;
        bool valid;
    };
    Chassis chassis[256]{};

    void updateChassis(D3DXMATRIX &inverse, const D3DXMATRIX &world, unsigned mode) {
        const auto key = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&world));
        auto &slot = chassis[(key * 2654435761u) >> 24];
        if (slot.valid && slot.mode == mode && std::memcmp(&slot.world, &world, sizeof(world)) == 0) {
            inverse = slot.inverse;
            return;
        }
        if (D3DXMatrixInverse(&inverse, nullptr, &world))
            slot = {world, inverse, mode, true};
    }

    void update(D3DXMATRIX &world, D3DXMATRIX &inverse, const D3DXMATRIX &local,
                const D3DXMATRIX &parent, bool mirrored, unsigned mode) {
        static_assert(sizeof(D3DXMATRIX) == 16 * sizeof(float));
        // The address selects storage only. No robot pointers survive a call.
        const auto key = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&world));
        auto &slot = entries[(key * 2654435761u) >> 22];
        if (slot.valid && slot.mode == mode && slot.mirrored == mirrored &&
            std::memcmp(&slot.parent, &parent, sizeof(parent)) == 0 &&
            std::memcmp(&slot.local, &local, sizeof(local)) == 0) {
            world = slot.world;
            inverse = slot.inverse;
            return;
        }

        world = local * parent;
        if (mirrored) {
            world._11 = -world._11;
            world._12 = -world._12;
            world._13 = -world._13;
        }
        // A singular matrix leaves the destination dependent on its prior state.
        if (!D3DXMatrixInverse(&inverse, nullptr, &world)) return;
        slot = {local, parent, world, inverse, mode, mirrored, true};
    }
};
thread_local RobotTransformCache robotTransforms;
} // namespace

void CMatrixRobot::RNeed(dword need) {
    DTRACE();

    if (m_CurrState == ROBOT_DIP || IsMustDie())
        return;

    if (need & m_RChange & (MR_Graph)) {
        m_RChange &= ~MR_Graph;

        std::wstring name, name_file;
        std::wstring path;

        for (int i = 0; i < m_UnitCnt; i++) {
            if (!m_Unit[i].m_Graph) {
                switch (m_Unit[i].m_Type) {
                    case MRT_CHASSIS:
                        path = OBJECT_PATH_ROBOT_CHASSIS;
                        break;
                    case MRT_WEAPON:
                        path = OBJECT_PATH_ROBOT_WEAPON;
                        break;
                    case MRT_ARMOR:
                        path = OBJECT_PATH_ROBOT_ARMOR;
                        break;
                    case MRT_HEAD:
                        path = OBJECT_PATH_ROBOT_HEAD;
                        break;
                    default:
                        ERROR_S(L"Unknown robot unit type");
                }
                path += utils::format(L"%d", static_cast<int>(m_Unit[i].u1.s1.m_Kind));

                // Every side wears the same armour texture (the "_e" enemy look used to go to every
                // side but the one shown); sides 2..4 get it in their colour (CMatrixMap::LoadSide).
                // (Only a texture read from a file gets its own copy per side; one made in memory
                // under the plain name is used as it is.)
                name = path.c_str();
                if (m_Side >= 2 && CFile::FileExist(name_file, path.c_str(), L"png~dds"))
                    name += utils::format(L"?Side%d", m_Side);

                m_Unit[i].m_Graph = LoadObject((path + L".vo").c_str(), g_MatrixHeap, true, name.c_str());

                m_Unit[i].m_Graph->SetAnimByName(ANIMATION_NAME_IDLE);
            }
        }
    }
    DCP();
    if (need & m_RChange & (MR_Matrix)) {
        SimProfile::Scope transforms(SimProfile::RobotTransforms);
        m_RChange &= ~MR_Matrix;
        float roboz;
        D3DXVECTOR3 side, up;
        if (m_CurrState == ROBOT_IN_SPAWN || m_CurrState == ROBOT_BASE_CAPTURE) {
            DCP();
#if defined _TRACE || defined _DEBUG
            if (TruncFloat(m_PosX * INVERT(GLOBAL_SCALE)) >= (g_MatrixMap->m_Size.x) ||
                TruncFloat(m_PosY * INVERT(GLOBAL_SCALE)) >= g_MatrixMap->m_Size.y || m_PosX < 0 || m_PosY < 0) {
#ifdef _DEBUG
                debugbreak();
#endif
                ERROR_S(L"Crash!");
            }
#endif
            DCP();
            SMatrixMapUnit *mu = g_MatrixMap->UnitGet(TruncFloat(m_PosX * INVERT(GLOBAL_SCALE)),
                                                      TruncFloat(m_PosY * INVERT(GLOBAL_SCALE)));
            DCP();
            if (mu->m_Base) {
                roboz = mu->m_Base->GetFloorZ();
            }
            else {
                MustDie();
                return;
            }

            DCP();
            SwitchAnimation(ANIMATION_STAY);
            DCP();
        }
        else if (m_CurrState == ROBOT_CARRYING) {
            DCP();
            D3DXVec3Normalize(&up, &m_CargoFlyer->GetCarryData()->m_RobotUp);
            D3DXVec3Cross(&side, &m_Forward, &up);
            D3DXVec3Normalize(&side, &side);
            D3DXVec3Cross(&m_Forward, &up, &side);

            m_Core->m_Matrix._11 = side.x;
            m_Core->m_Matrix._12 = side.y;
            m_Core->m_Matrix._13 = side.z;
            m_Core->m_Matrix._14 = 0;
            m_Core->m_Matrix._21 = m_Forward.x;
            m_Core->m_Matrix._22 = m_Forward.y;
            m_Core->m_Matrix._23 = m_Forward.z;
            m_Core->m_Matrix._24 = 0;
            m_Core->m_Matrix._31 = up.x;
            m_Core->m_Matrix._32 = up.y;
            m_Core->m_Matrix._33 = up.z;
            m_Core->m_Matrix._34 = 0;
            // m_Core->m_Matrix._41 = m_PosX;                     
            // m_Core->m_Matrix._42 = m_PosY;
            // m_Core->m_Matrix._43 = roboz;
            m_Core->m_Matrix._44 = 1;

            m_HullForward = m_Forward;

            SwitchAnimation(ANIMATION_OFF);

            goto skip_matrix;
        }
        else if (m_CurrState == ROBOT_BASE_MOVEOUT) {
            DCP();
            SMatrixMapUnit *u = g_MatrixMap->UnitGet(TruncFloat(m_PosX * INVERT(GLOBAL_SCALE)),
                                                     TruncFloat(m_PosY * INVERT(GLOBAL_SCALE)));
            if (u->IsLand() || u->IsWater()) {
                roboz = g_MatrixMap->GetZ(m_PosX, m_PosY);
            }
            else {
                roboz = u->m_Base->GetFloorZ();
            }

            SwitchAnimation(ANIMATION_MOVE);
        }
        else if (m_CurrState == ROBOT_FALLING) {
            DCP();
            SwitchAnimation(ANIMATION_OFF);

            goto skip_matrix;
        }
        else if (m_CurrState == ROBOT_EMBRYO) {
            DCP();
            roboz = 0;
            SwitchAnimation(ANIMATION_STAY);
        }
        else {
            DCP();
            roboz = Z_From_Pos();
        }

        {
            D3DXVECTOR3 tmp_forward;

            // D3DXVec3Normalize(&up, (D3DXVECTOR3*)&m_Unit[0].m_Matrix._31);
            D3DXVec3Normalize(&up, (D3DXVECTOR3 *)&m_Core->m_Matrix._31);
            // g_MatrixMap->GetNormal(&up, m_PosX,m_PosY);
            D3DXVec3Cross(&side, &m_Forward, &up);
            D3DXVec3Normalize(&side, &side);
            D3DXVec3Cross(&tmp_forward, &up, &side);

            m_Core->m_Matrix._11 = side.x;
            m_Core->m_Matrix._12 = side.y;
            m_Core->m_Matrix._13 = side.z;
            m_Core->m_Matrix._14 = 0;
            m_Core->m_Matrix._21 = tmp_forward.x;
            m_Core->m_Matrix._22 = tmp_forward.y;
            m_Core->m_Matrix._23 = tmp_forward.z;
            m_Core->m_Matrix._24 = 0;
            m_Core->m_Matrix._31 = up.x;
            m_Core->m_Matrix._32 = up.y;
            m_Core->m_Matrix._33 = up.z;
            m_Core->m_Matrix._34 = 0;
            m_Core->m_Matrix._41 = m_PosX;
            m_Core->m_Matrix._42 = m_PosY;
            m_Core->m_Matrix._43 = roboz;
            m_Core->m_Matrix._44 = 1;
        }
    skip_matrix:

        DCP();

        // if (m_Unit[0].m_Kind == RUK_CHASSIS_HOVERCRAFT)
        //{
        //    double a = ((((DWORD)this) >> 3) & 1024)/1024*M_PI + double(g_MatrixMap->GetTime() & 1023) / 1024 * 2 *
        //    M_PI; double r = 1;

        //    m_Matrix._43 += float(r * sin(a));
        //}

        const auto transformMode = _controlfp(0, 0);
        auto &transformsCache = robotTransforms;
        transformsCache.updateChassis(m_Core->m_IMatrix, m_Core->m_Matrix, transformMode);
        DCP();

        // int cntweaponset=0;
        int narmor = -1;

        D3DXMATRIX m;
        const D3DXMATRIX *tm;
        D3DXVECTOR3 p;
        // calc main matrix
        {
            DCP();
            ASSERT(m_Unit[0].m_Type == MRT_CHASSIS);
            DCP();

            ASSERT(m_Unit[0].m_Graph);
            DCP();
            tm = m_Unit[0].m_Graph->GetMatrixById(1);
            DCP();
            p = *(D3DXVECTOR3 *)&tm->_41;

            DCP();
            m_Unit[0].m_Matrix = m_Core->m_Matrix;
            m_Unit[0].u1.s1.m_IMatrix = m_Core->m_IMatrix;
        }

        bool robot_has_repair_weapon = false;

        for (int i = 1; i < m_UnitCnt; i++) {
            DCP();
            if (m_Unit[i].m_Type == MRT_WEAPON) {
                ASSERT(narmor >= 0);

                if (!robot_has_repair_weapon && m_Unit[i].u1.s1.m_Kind == RUK_WEAPON_REPAIR) {
                    robot_has_repair_weapon = true;
                }

                tm = m_Unit[narmor].m_Graph->GetMatrixById(m_Unit[i].u1.s1.m_LinkMatrix);
                transformsCache.update(m_Unit[i].m_Matrix, m_Unit[i].u1.s1.m_IMatrix, *tm,
                                       m_Unit[narmor].m_Matrix, m_Unit[i].u1.s1.m_Invert, transformMode);
            }
            else if (m_Unit[i].m_Type == MRT_ARMOR) {
                narmor = i;
                // D3DXMatrixRotationZ(&m,m_HullRotAngle);
                D3DXMatrixIdentity(&m);
                D3DXVECTOR3 th;
                D3DXVec3TransformNormal(&th, &m_HullForward, &m_Core->m_IMatrix);

                m._21 = th.x;
                m._22 = th.y;
                m._11 = th.y;
                m._12 = -th.x;

                if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC) {
                    if (CMatrixSideUnit *driver = AsRobot()->Driver())
                        p = driver->CorrectArcadedRobotArmorP(p, this);
                }

                goto calc;
            }
            else if (m_Unit[i].m_Type == MRT_HEAD) {
                D3DXMatrixIdentity(&m);
                D3DXVECTOR3 th;
                D3DXVec3TransformNormal(&th, &m_HullForward, &m_Core->m_IMatrix);

                m._21 = th.x;
                m._22 = th.y;
                m._11 = th.y;
                m._12 = -th.x;

                goto calc;
            }
            else {
                D3DXMatrixRotationZ(&m, m_Unit[i].u1.s1.m_Angle);
            calc:
                *(D3DXVECTOR3 *)&m._41 = p;
                transformsCache.update(m_Unit[i].m_Matrix, m_Unit[i].u1.s1.m_IMatrix, m,
                                       m_Core->m_Matrix, false, transformMode);

                ASSERT(m_Unit[i].m_Graph);
                tm = m_Unit[i].m_Graph->GetMatrixById(1);

                p.x += tm->_41 * m._11 + tm->_42 * m._21;
                p.y += tm->_41 * m._12 + tm->_42 * m._22;
                p.z += tm->_43;
            }
        }
        DecorHeadPlace(p);  // the Reparator's head, where a head would stand

        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_ANTIGRAVITY) {
            // D3DXMATRIX mx;
            // BuildRotateMatrix(mx, *(D3DXVECTOR3 *)&m_Unit[narmor].m_Matrix._41, *(D3DXVECTOR3 *)&m_Matrix._11,
            // -0.4f); m_Unit[0].m_Matrix *= mx; D3DXMatrixInverse(&m_Unit[0].m_IMatrix, NULL, &m_Unit[0].m_Matrix);

            D3DXVECTOR3 spos;
            const D3DXMATRIX *m = m_Unit[0].m_Graph->GetMatrixById(10);
            D3DXVECTOR3 sdir = -*(D3DXVECTOR3 *)&m->_21;
            D3DXVec3TransformCoord(&spos, (D3DXVECTOR3 *)&m->_41, &m_Unit[0].m_Matrix);
            D3DXVec3TransformNormal(&sdir, &sdir, &m_Unit[0].m_Matrix);
            m_ChassisData.u1.s1.m_LStream->SetPos(spos, spos + sdir * m_ChassisData.u1.s1.m_StreamLen);

            m = m_Unit[0].m_Graph->GetMatrixById(11);
            sdir = -*(D3DXVECTOR3 *)&m->_21;
            D3DXVec3TransformCoord(&spos, (D3DXVECTOR3 *)&m->_41, &m_Unit[0].m_Matrix);
            D3DXVec3TransformNormal(&sdir, &sdir, &m_Unit[0].m_Matrix);
            m_ChassisData.u1.s1.m_RStream->SetPos(spos, spos + sdir * m_ChassisData.u1.s1.m_StreamLen);
        }

        if (robot_has_repair_weapon) {
            if (IsInterfaceDraw()) {
                for (int i = 0; i < m_UnitCnt; i++) {
                    if (m_Unit[i].m_Type == MRT_WEAPON && m_Unit[i].u1.s1.m_Kind == RUK_WEAPON_REPAIR) {
                        if (m_Unit[i].u1.s1.m_WeaponRepairData == NULL) {
                            m_Unit[i].u1.s1.m_WeaponRepairData = SWeaponRepairData::Allocate();
                        }

                        m_Unit[i].u1.s1.m_WeaponRepairData->Update(m_Unit + i);
                    }
                }

                need &= ~(MR_ShadowStencil);
                m_RChange &= ~(MR_ShadowStencil);
            }
            else {
                int cnt = this->AsRobot()->m_WeaponsCnt;
                for (int i = 0; i < cnt; ++i) {
                    SBotWeapon *w = this->AsRobot()->m_Weapons + i;
                    w->UpdateRepair();
                }
            }
        }
    }
    /*
    if(need & m_RChange & (MR_Sort)) {
        m_RChange&=~MR_Sort;

        D3DXVECTOR3 pz=D3DXVECTOR3(0,0,0);
        D3DXVec3TransformCoord(&pz,&pz,&(m_Matrix*g_MatrixMap->GetSortMatrix()));
        m_Z=pz.z;
    }
    if(need & m_RChange & (MR_GraphSort)) {
        m_RChange&=~MR_GraphSort;

        for(int i=0;i<m_UnitCnt;i++) {
            ASSERT(m_Unit[i].m_Graph);
            m_Unit[i].m_Graph->SortIndexForAlpha(m_Matrix*g_MatrixMap->GetViewMatrix());
        }
    }
    */
    if (need & m_RChange & MR_ShadowStencil) {
        m_RChange &= ~MR_ShadowStencil;

        if (m_ShadowType != SHADOW_STENCIL) {
            for (int i = 0; i < m_UnitCnt; i++) {
                if (m_Unit[i].u1.s1.m_ShadowStencil) {
                    HDelete(CVOShadowStencil, m_Unit[i].u1.s1.m_ShadowStencil, g_MatrixHeap);
                    m_Unit[i].u1.s1.m_ShadowStencil = NULL;
                }
            }
            if (m_DecorShadow) {
                HDelete(CVOShadowStencil, m_DecorShadow, g_MatrixHeap);
                m_DecorShadow = NULL;
            }
        }
        else {
            for (int i = 0; i < m_UnitCnt; i++) {
                ASSERT(m_Unit[i].m_Graph);
                ASSERT(m_Unit[i].m_Graph->VO());

                // if(m_Unit[i].m_Graph->VO()->EdgeExist()) {

                if (!m_Unit[i].u1.s1.m_ShadowStencil)
                    m_Unit[i].u1.s1.m_ShadowStencil = HNew(g_MatrixHeap) CVOShadowStencil();

                //					if(!(m_Unit[i].m_Graph->VO()->EdgeExist())) m_Unit[i].m_Graph->VO()->EdgeBuild();

                // STENCIL
                // m_Unit[i].u1.s1.m_ShadowStencil->Build(*(m_Unit[i].m_Graph->VO()),m_Unit[i].m_Graph->FrameVO(),
                //    g_MatrixMap->m_LightMain,m_Unit[i].m_Matrix,IsNearBase()?g_MatrixMap->m_ShadowPlaneCutBase:g_MatrixMap->m_ShadowPlaneCut);

                D3DXVECTOR3 light;
                D3DXVec3TransformNormal(&light, &g_MatrixMap->m_LightMain, &m_Unit[i].u1.s1.m_IMatrix);

                // D3DXPLANE cutpl;
                // D3DXPlaneTransform(&cutpl,
                // IsNearBase()?(&g_MatrixMap->m_ShadowPlaneCutBase):(&g_MatrixMap->m_ShadowPlaneCut),
                // &m_Unit[i].m_IMatrix);

                float len = (GetRadius() * 2) + m_Unit[i].m_Matrix._43 -
                            (IsNearBase() ? g_MatrixMap->m_GroundZBase : g_MatrixMap->m_GroundZ);

                m_Unit[i].u1.s1.m_ShadowStencil->Build(*(m_Unit[i].m_Graph->VO()), m_Unit[i].m_Graph->GetVOFrame(), light,
                                                 len, m_Unit[i].u1.s1.m_Invert != 0);

                if (!m_Unit[i].u1.s1.m_ShadowStencil->IsReady()) {
                    HDelete(CVOShadowStencil, m_Unit[i].u1.s1.m_ShadowStencil, g_MatrixHeap);
                    m_Unit[i].u1.s1.m_ShadowStencil = NULL;
                }
            }
            if (m_DecorHead) {
                if (!m_DecorShadow)
                    m_DecorShadow = HNew(g_MatrixHeap) CVOShadowStencil();
                D3DXMATRIX im;
                D3DXMatrixInverse(&im, NULL, &m_DecorHeadMatrix);
                D3DXVECTOR3 light;
                D3DXVec3TransformNormal(&light, &g_MatrixMap->m_LightMain, &im);
                float len = (GetRadius() * 2) + m_DecorHeadMatrix._43 -
                            (IsNearBase() ? g_MatrixMap->m_GroundZBase : g_MatrixMap->m_GroundZ);
                m_DecorShadow->Build(*m_DecorHead->VO(), m_DecorHead->GetVOFrame(), light, len, false);
                if (!m_DecorShadow->IsReady()) {
                    HDelete(CVOShadowStencil, m_DecorShadow, g_MatrixHeap);
                    m_DecorShadow = NULL;
                }
            }
        }
    }
    if (need & m_RChange & MR_ShadowProjGeom) {
        m_RChange &= ~MR_ShadowProjGeom;

        if (m_ShadowType != SHADOW_PROJ_DYNAMIC) {
            if (m_ShadowProj) {
                HDelete(CVOShadowProj, m_ShadowProj, g_MatrixHeap);
                m_ShadowProj = NULL;
            }
        }
        else {
            if (!m_ShadowProj)
                m_ShadowProj = HNew(g_MatrixHeap) CVOShadowProj(g_MatrixHeap);

            BYTE *buf = (BYTE *)_alloca(sizeof(CVectorObjectAnim *) * m_UnitCnt + sizeof(int) * m_UnitCnt +
                                        sizeof(D3DXMATRIX) * m_UnitCnt);
            CVectorObjectAnim **obj = (CVectorObjectAnim **)buf;
            int *noframe = (int *)(buf + sizeof(CVectorObjectAnim *) * m_UnitCnt);
            D3DXMATRIX *wm = (D3DXMATRIX *)(buf + sizeof(CVectorObjectAnim *) * m_UnitCnt + sizeof(int) * m_UnitCnt);

            for (int i = 0; i < m_UnitCnt; i++) {
                ASSERT(m_Unit[i].m_Graph);
                ASSERT(m_Unit[i].m_Graph->VO());

                obj[i] = m_Unit[i].m_Graph;
                noframe[i] = m_Unit[i].m_Graph->GetVOFrame();
                wm[i] = m_Unit[i].m_Matrix * m_Core->m_IMatrix;
            }

            ShadowProjBuildGeomList(*m_ShadowProj, m_UnitCnt, obj, noframe, wm, m_Core->m_Matrix, m_Core->m_IMatrix,
                                    g_MatrixMap->m_LightMain, int(100 / GLOBAL_SCALE), false);

            if (!(m_ShadowProj->IsProjected())) {
                HDelete(CVOShadowProj, m_ShadowProj, g_MatrixHeap);
                m_ShadowProj = NULL;
            }
        }
    }
    if (need & m_RChange & MR_ShadowProjTex) {
        m_RChange &= ~MR_ShadowProjTex;

        if (m_ShadowProj != NULL) {
            BYTE *buf = (BYTE *)_alloca(sizeof(CVectorObjectAnim *) * m_UnitCnt + sizeof(int) * m_UnitCnt +
                                        sizeof(D3DXMATRIX) * m_UnitCnt);
            CVectorObjectAnim **obj = (CVectorObjectAnim **)buf;
            int *noframe = (int *)(buf + sizeof(CVectorObjectAnim *) * m_UnitCnt);
            D3DXMATRIX *wm = (D3DXMATRIX *)(buf + sizeof(CVectorObjectAnim *) * m_UnitCnt + sizeof(int) * m_UnitCnt);

            for (int i = 0; i < m_UnitCnt; i++) {
                ASSERT(m_Unit[i].m_Graph);
                ASSERT(m_Unit[i].m_Graph->VO());

                obj[i] = m_Unit[i].m_Graph;
                noframe[i] = m_Unit[i].m_Graph->GetVOFrame();
                wm[i] = m_Unit[i].m_Matrix * m_Core->m_IMatrix;
            }

            CTexture *tex = NULL;

            ShadowProjBuildTextureList(*m_ShadowProj, m_UnitCnt, obj, tex, noframe, wm, m_Core->m_Matrix,
                                       m_Core->m_IMatrix, g_MatrixMap->m_LightMain, m_ShadowSize);
        }
    }
}

void CMatrixRobot::DoAnimation(int cms) {
    // non chassis animation
    for (int i = 1; i < m_UnitCnt; i++) {
        if (m_Unit[i].m_Graph) {
            if (m_Unit[i].m_Graph->Takt(cms)) {
                if (m_ShadowType == SHADOW_STENCIL)
                    RChange(MR_ShadowStencil);
                else if (m_ShadowType == SHADOW_PROJ_DYNAMIC)
                    RChange(MR_ShadowProjTex);
            }

            if (m_Unit[i].m_Graph->IsAnimEnd()) {
                m_Unit[i].m_Graph->SetAnimByName(ANIMATION_NAME_IDLE);
            }
        }
    }

    if (m_Animation == ANIMATION_STAY || m_Animation == ANIMATION_BEGINMOVE || m_Animation == ANIMATION_ENDMOVE ||
        m_Animation == ANIMATION_BEGINMOVE_BACK || m_Animation == ANIMATION_ENDMOVE_BACK) {
        if ((m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_HOVERCRAFT) || (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC) ||
            (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_ANTIGRAVITY)) {
            for (int i = 0; i < 1; i++) {
                // if (m_Unit[i].m_Type != MRT_CHASSIS) continue;
                if (m_Unit[i].m_Graph) {
                    if (m_Unit[i].m_Graph->Takt(cms)) {
                        if (m_ShadowType == SHADOW_STENCIL)
                            RChange(MR_ShadowStencil);
                        else if (m_ShadowType == SHADOW_PROJ_DYNAMIC)
                            RChange(MR_ShadowProjTex);
                    }
                }
            }

            goto endanim;
        }
    }
    if (m_Animation == ANIMATION_ROTATE) {
        for (int i = 0; i < 1; i++) {
            // if (m_Unit[i].m_Type != MRT_CHASSIS) continue;
            if (m_Unit[i].m_Graph) {
                float k = 1;
                if (m_Unit[i].u1.s1.m_Kind == RUK_CHASSIS_TRACK) {
                    k = float(ANIMSPEED_CHAISIS_TRACK) / m_RotSpeed;
                }
                else if (m_Unit[i].u1.s1.m_Kind == RUK_CHASSIS_WHEEL) {
                    k = float(ANIMSPEED_CHAISIS_WHEEL) / m_RotSpeed;
                }
                else if (m_Unit[i].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC) {
                    k = float(ANIMSPEED_CHAISIS_PNEUMATIC) / m_RotSpeed;
                }

                if (k > 3)
                    k = 3;
                bool changed = false;
                TickProgress::advance(m_Unit[i].u1.s1.m_NextAnimTime, g_MatrixMap->GetTime(), true, [&] {
                    changed = true;
                    return std::max(k * float(m_Unit[i].m_Graph->NextFrame()), 0.1f);
                });
                if (changed) {
                    if (m_ShadowType == SHADOW_STENCIL)
                        RChange(MR_ShadowStencil);
                    else if (m_ShadowType == SHADOW_PROJ_DYNAMIC)
                        RChange(MR_ShadowProjTex);
                }
            }
        }
        SwitchAnimation(ANIMATION_STAY);
        goto endanim;
    }
    if (m_Animation == ANIMATION_MOVE || m_Animation == ANIMATION_BEGINMOVE || m_Animation == ANIMATION_ENDMOVE ||
        m_Animation == ANIMATION_MOVE_BACK || m_Animation == ANIMATION_BEGINMOVE_BACK ||
        m_Animation == ANIMATION_ENDMOVE_BACK) {
        for (int i = 0; i < 1; i++) {
            // if (m_Unit[i].m_Type != MRT_CHASSIS) continue;
            if (m_Unit[i].m_Graph) {
                float k = 1;
                if (m_Unit[i].u1.s1.m_Kind == RUK_CHASSIS_TRACK) {
                    k = float(ANIMSPEED_CHAISIS_TRACK) / m_Speed;
                }
                else if (m_Unit[i].u1.s1.m_Kind == RUK_CHASSIS_WHEEL) {
                    k = float(ANIMSPEED_CHAISIS_WHEEL) / m_Speed;
                }
                else if (m_Unit[i].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC) {
                    k = float(ANIMSPEED_CHAISIS_PNEUMATIC) / m_Speed;
                }

                if (k > 3)
                    k = 3;
                bool changed = false;
                TickProgress::advance(m_Unit[i].u1.s1.m_NextAnimTime, g_MatrixMap->GetTime(), true, [&] {
                    changed = true;
                    return std::max(k * float(m_Unit[i].m_Graph->NextFrame()), 0.1f);
                });
                if (changed) {
                    if (m_ShadowType == SHADOW_STENCIL)
                        RChange(MR_ShadowStencil);
                    else if (m_ShadowType == SHADOW_PROJ_DYNAMIC)
                        RChange(MR_ShadowProjTex);
                }
            }
        }
    }
endanim:;
}

void SMatrixRobotUnit::PrepareForDIP(void) {
    DTRACE();
    const auto kind = u1.s1.m_Kind;
    const bool mounted = m_Type == MRT_WEAPON;
    const int slot = mounted ? u1.s1.m_Slot : 0;
    const int link = mounted ? u1.s1.m_LinkMatrix : 0;
    const bool invert = mounted && u1.s1.m_Invert != 0;
    if (u1.s1.m_ShadowStencil) {
        HDelete(CVOShadowStencil, u1.s1.m_ShadowStencil, g_MatrixHeap);
        u1.s1.m_ShadowStencil = nullptr;
    }
    if (u1.s1.m_WeaponRepairData) {
        u1.s1.m_WeaponRepairData->Release();
        u1.s1.m_WeaponRepairData = nullptr;
    }
#ifdef _DEBUG
    new(&Smoke()) SEffectHandler(DEBUG_CALL_INFO);
#endif
    Smoke().effect = NULL;
    u1.s2.m_Kind = kind;
    u1.s2.m_Slot = slot;
    u1.s2.m_LinkMatrix = link;
    u1.s2.m_Invert = invert;
}

void CMatrixRobot::ApplyNaklon(const D3DXVECTOR3 &dir) {
    // *(D3DXVECTOR3 *)&m_Core->m_Matrix._31;  // = LERPVECTOR(mul, *(D3DXVECTOR3*)&m_Core->m_Matrix._31, up);
    auto tmp = *(D3DXVECTOR3 *)&m_Core->m_Matrix._31 + dir;
    D3DXVec3Normalize((D3DXVECTOR3 *)&m_Core->m_Matrix._31, &tmp);
}

void CMatrixRobot::Takt(int cms) {
    DTRACE();

    if (m_CurrState != ROBOT_CARRYING && m_CurrState != ROBOT_FALLING && m_CurrState != ROBOT_IN_SPAWN &&
        m_CurrState != ROBOT_BASE_CAPTURE && m_CurrState != ROBOT_DIP) {
        if (FLAG(m_ObjectState, ROBOT_FLAG_ONWATER)) {
            m_KeelWaterCount += m_Speed * KEELWATER_SPAWN_FACTOR * cms;
        }
        else if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_HOVERCRAFT) {
            m_ChassisData.u1.s2.m_DustCount += (m_Speed + 1) * DUST_SPAWN_FACTOR * cms;
        }

        TickProgress::particles(m_KeelWaterCount, [&] {
            CMatrixEffect::CreateBillboard(NULL, D3DXVECTOR3(m_PosX, m_PosY, WATER_LEVEL), 5, 40, 0xFFFFFFFF,
                                           0x00FFFFFF, 3000, 0, TEXTURE_PATH_KEELWATER, m_Forward);
        });
        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_HOVERCRAFT) {
            TickProgress::particles(m_ChassisData.u1.s2.m_DustCount, [&] {
                D3DXVECTOR2 spd(m_Velocity.x, m_Velocity.y);
                spd *= 1.0f / LOGIC_TAKT_PERIOD;  // world units per millisecond
                CMatrixEffect::CreateDust(NULL, *(D3DXVECTOR2 *)&GetGeoCenter(), spd, 500);
            });
        }
    }

    // RChange(MR_Matrix);
}

void CMatrixRobot::AnimationTakt(int cms) {
    if (m_Unit[0].u1.s1.m_Kind != RUK_CHASSIS_PNEUMATIC)
        DoAnimation(cms);  // pneumatic chassis animate in logic
}

bool CMatrixRobot::PickFull(const D3DXVECTOR3 &orig, const D3DXVECTOR3 &dir, float *outt) const {
    DTRACE();
    if (m_CurrState == ROBOT_DIP)
        return false;
    for (int i = 0; i < m_UnitCnt; i++) {
        if (m_Unit[i].m_Graph) {
            if (m_Unit[i].m_Graph->PickFull(m_Unit[i].m_Matrix, m_Unit[i].u1.s1.m_IMatrix, orig, dir, outt))
                return true;
        }
    }
    return false;
}

bool CMatrixRobot::Pick(const D3DXVECTOR3 &orig, const D3DXVECTOR3 &dir, float *outt) const {
    DTRACE();
    if (m_CurrState == ROBOT_DIP)
        return false;
    for (int i = 0; i < m_UnitCnt; i++) {
        if (m_Unit[i].m_Graph) {
            if (m_Unit[i].m_Graph->Pick(m_Unit[i].m_Matrix, m_Unit[i].u1.s1.m_IMatrix, orig, dir, outt))
                return true;
        }
    }
    return false;
}

void CMatrixRobot::FreeDynamicResources(void) {
    DTRACE();

    if (m_ShadowProj && (m_ShadowType == SHADOW_PROJ_DYNAMIC)) {
        HDelete(CVOShadowProj, m_ShadowProj, g_MatrixHeap);
        m_ShadowProj = NULL;
        RChange(MR_ShadowProjGeom);
    }
    else if (m_ShadowType == SHADOW_STENCIL) {
        for (int i = 0; i < m_UnitCnt; ++i) {
            if (m_Unit[i].u1.s1.m_ShadowStencil)
                m_Unit[i].u1.s1.m_ShadowStencil->DX_Free();
        }
        if (m_DecorShadow)
            m_DecorShadow->DX_Free();
    }
}

void CMatrixRobot::BeforeDraw(void) {
    DTRACE();

    if (IsMustDie())
        return;

    // RNeed(MR_Matrix|MR_Graph|MR_GraphSort|MR_ShadowStencil|MR_ShadowProj);
    DWORD sh = (g_Config.m_ShowProjShadows ? (MR_ShadowProjGeom | MR_ShadowProjTex) : 0) |
               (g_Config.m_ShowStencilShadows ? MR_ShadowStencil : 0);
    // Same cutoff as the caster list. Keep dirty shadow bits for the next visible frame.
    const bool shadows=IsInterfaceDraw() || m_CamDistSq < DRAW_SHADOWS_DISTANCE_SQ;
    RNeed(MR_Matrix | MR_Graph | (shadows ? sh : 0));

    if (m_ShowHitpointTime > 0 && m_HitPoint > 0 && m_CurrState != ROBOT_DIP) {
        D3DXVECTOR3 pos(*(D3DXVECTOR3 *)&m_Core->m_Matrix._41);
        pos.z += 20;

        if (TRACE_STOP_NONE ==
            g_MatrixMap->Trace(NULL, g_MatrixMap->m_Camera.GetFrustumCenter(), pos, TRACE_LANDSCAPE, NULL)) {
            D3DXVECTOR2 p = g_MatrixMap->m_Camera.Project(pos, g_MatrixMap->GetIdentityMatrix());
            m_PB.Modify(p.x - (PB_ROBOT_WIDTH * 0.5f), p.y - GetRadius(), m_HitPoint * m_MaxHitPointInversed);
        }
    }
    if (m_DecorHead)
        m_DecorHead->BeforeDraw();
    if (g_Config.m_ShowStencilShadows && !IsInterfaceDraw()) {
        for (int i = 0; i < m_UnitCnt; i++) {
            m_Unit[i].m_Graph->BeforeDraw();
            if (shadows && m_CurrState != ROBOT_DIP && m_Unit[i].u1.s1.m_ShadowStencil)
                m_Unit[i].u1.s1.m_ShadowStencil->BeforeRender();
        }
        if (shadows && m_CurrState != ROBOT_DIP && m_DecorShadow)
            m_DecorShadow->BeforeRender();
    }
    if (m_CurrState != ROBOT_DIP && m_ShadowProj && g_Config.m_ShowProjShadows && shadows)
        m_ShadowProj->BeforeRender();

    if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_ANTIGRAVITY) {
        m_ChassisData.u1.s1.m_LStream->BeforeDraw();
    }
}

bool CMatrixRobot::ChassisSidesTakt() {
    // ChassisMotion (the interface fixes mod): the sides' frames are its code.
    const auto hook = ModHooks::hooks().chassis_sides;
    if (Mods::switches().chassis_motion && hook)
        return hook(*this);
    m_ChassisSides.time = -1;
    return false;
}

int CMatrixRobot::ChassisSideFrame(int side) const {
    CVectorObjectAnim *graph = m_Unit[0].m_Graph;
    const int anim = graph->GetAnimIndex();
    const int count = std::max(1, graph->VO()->GetAnimFramesCount(anim));
    int frame = int(std::floor(m_ChassisSides.frames[side])) % count;
    if (frame < 0)
        frame += count;
    return graph->VO()->GetAnimFrameIndex(anim, frame);
}

void CMatrixRobot::Draw(void) {
    uintptr_t coltex = (uintptr_t)g_MatrixMap->GetSideColorTexture(m_Side)->Tex();
    // ChassisMotion: each half of the chassis (cut by the plane across it through its centre) at its side's frame.
    const bool sides = !IsInterfaceDraw() && ChassisSidesTakt();
    auto draw = [&](int i) {
        if (i != 0 || !sides) {
            m_Unit[i].m_Graph->Draw(coltex);
            return;
        }
        const D3DXMATRIX &m = m_Unit[0].m_Matrix;
        D3DXVECTOR3 across(m._11, m._12, m._13);
        D3DXVec3Normalize(&across, &across);
        const float d = -D3DXVec3Dot(&across, (const D3DXVECTOR3 *)&m._41);
        for (int side = 0; side < 2; ++side) {
            const float k = side ? -1.0f : 1.0f;
            const float plane[4] = {k * across.x, k * across.y, k * across.z, k * d};
            ASSERT_DX(g_D3DD->SetClipPlane(0, plane));
            g_D3DD->SetRenderState(D3DRS_CLIPPLANEENABLE, D3DCLIPPLANE0);
            m_Unit[0].m_Graph->DrawFrame(ChassisSideFrame(side), coltex);
        }
        g_D3DD->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    };
    // g_D3DD->SetRenderState( D3DRS_NORMALIZENORMALS,  TRUE );

    for (int i = 0; i < 4; i++) {
        ASSERT_DX(g_D3DD->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, *((LPDWORD)(&g_MatrixMap->m_BiasRobots))));
    }

    if (m_CurrState == ROBOT_DIP) {
        for (int i = 0; i < m_UnitCnt; i++) {
            if (m_Unit[i].u1.s2.m_TTL <= 0)
                continue;
            g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFF808080);
            ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &(m_Unit[i].m_Matrix)));
            if (m_Unit[i].u1.s1.m_Invert) {
                g_D3DD->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
                m_Unit[i].m_Graph->Draw(coltex);
                g_D3DD->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
            }
            else {
                m_Unit[i].m_Graph->Draw(coltex);
            }
        }
        if (m_DecorHead && m_DecorTTL > 0) {
            g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFF808080);
            ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &m_DecorHeadMatrix));
            m_DecorHead->Draw(coltex);
        }
    }
    else {
        for (int i = 0; i < m_UnitCnt; i++) {
            ASSERT(m_Unit[i].m_Graph);
            if (!IsInterfaceDraw() && (i!=0 || !sides) &&
                DrawRobotModule(m_Unit[i].m_Graph,m_Unit[i].m_Matrix,m_Core->m_TerainColor,coltex,
                                m_Unit[i].u1.s1.m_Invert!=0)) continue;
            g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR, m_Core->m_TerainColor);

            ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &(m_Unit[i].m_Matrix)));
            if (m_Unit[i].u1.s1.m_Invert) {
                g_D3DD->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
                draw(i);
                g_D3DD->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
            }
            else {
                draw(i);
            }
        }
        // Before any light: in a picture a light is drawn at once (DrawNow) and leaves the billboards' vertex format.
        if (m_DecorHead) {
            g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR, m_Core->m_TerainColor);
            ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &m_DecorHeadMatrix));
            m_DecorHead->Draw(coltex);
        }
        for (int i = 0; i < m_UnitCnt; i++) {
            if (!m_Unit[i].m_Graph->HasLights()) continue;
            if (IsInterfaceDraw()) {
                m_Unit[i].m_Graph->DrawLights(true, m_Unit[i].m_Matrix, &g_MatrixMap->m_Camera.GetDrawNowIView());
            }
            else {
                m_Unit[i].m_Graph->DrawLights(false, m_Unit[i].m_Matrix, NULL);
            }
        }
        if (m_DecorHead) {
            if (IsInterfaceDraw())  // as the units' lights
                m_DecorHead->DrawLights(true, m_DecorHeadMatrix, &g_MatrixMap->m_Camera.GetDrawNowIView());
            else
                m_DecorHead->DrawLights(false, m_DecorHeadMatrix, NULL);
        }

        //#ifdef _DEBUG
        //
        //        // draw foots
        //
        //        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC && m_Animation == ANIMATION_MOVE)
        //        {
        //
        //            int vof = m_Unit[0].m_Graph->GetVOFrame();
        //            D3DXVECTOR3 p;
        //            p.x = m_Pneumaic[vof].foot.x;
        //            p.y = m_Pneumaic[vof].foot.y;
        //            p.z = 0;
        //
        //            D3DXVec3TransformCoord(&p, &p, &m_Unit[0].m_Matrix);
        //            CHelper::Create(1)->Line(p, p + D3DXVECTOR3(0,0,100));
        //        }
        //
        //#endif
    }
    // g_D3DD->SetRenderState( D3DRS_NORMALIZENORMALS,  FALSE );

    /*
    for (int k=0; k<100; ++k)
    {
        D3DXVECTOR3 d(FSRND(1),FSRND(1),FSRND(1));
        D3DXVec3Normalize(&d, &d);
        CHelper::Create(1,0)->Line(m_GeoCenter, m_GeoCenter + d*m_Radius);
    }
    */

    if (m_CurrState == ROBOT_DIP)
        return;

    if (m_CamDistSq > MAX_EFFECT_DISTANCE_SQ)
        return;

    if (!FLAG(g_MatrixMap->m_Flags, MMFLAG_OBJECTS_DRAWN)) {
        if (IsInterfaceDraw()) {
            for (int i = 0; i < m_UnitCnt; i++) {
                if (m_Unit[i].m_Type == MRT_WEAPON && m_Unit[i].u1.s1.m_Kind == RUK_WEAPON_REPAIR) {
                    if (m_Unit[i].u1.s1.m_WeaponRepairData) {
                        // draw
                        m_Unit[i].u1.s1.m_WeaponRepairData->Draw(true);
                    }
                }
            }
            // The Reparator head's glow, as the repair weapon's (CreateTextures placed it).
            for (SWeaponRepairData *glow : m_DecorGlow)
                if (glow)
                    glow->Draw(true);
        }
        else {
            int cnt = this->AsRobot()->m_WeaponsCnt;
            for (int i = 0; i < cnt; ++i) {
                SBotWeapon *w = this->AsRobot()->m_Weapons + i;
                w->Draw(this->AsRobot());
            }
            for (SWeaponRepairData *glow : m_DecorGlow)
                if (glow)
                    glow->Draw(false);
        }

        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_ANTIGRAVITY) {
            if (IsInterfaceDraw()) {
                CVectorObject::DrawEnd();

                m_ChassisData.u1.s1.m_LStream->Draw(true);
                m_ChassisData.u1.s1.m_RStream->Draw(true);

                // CVectorObject::DrawBegin();
            }
            else {
                m_ChassisData.u1.s1.m_LStream->Draw();
                m_ChassisData.u1.s1.m_RStream->Draw();
            }
        }
    }
}

void CMatrixRobot::DrawShadowStencil(void) {
    DTRACE();

    if (m_ShadowType != SHADOW_STENCIL)
        return;

    if (this->AsRobot() == g_MatrixMap->GetPlayerSide()->GetArcadedObject()) {
        if (g_MatrixMap->m_Camera.FirstPerson())
            return;  // looked from (FirstPerson): the eye may be inside its shadow's volume
        if (!g_MatrixMap->m_Camera.IsInFrustum(*(D3DXVECTOR3 *)&m_Unit[1].m_Matrix._41))
            return;
    }

    if (m_CurrState == ROBOT_CARRYING) {
        if (m_PosX < 0 || m_PosY < 0 || m_PosX > (GLOBAL_SCALE * g_MatrixMap->m_Size.x) ||
            m_PosY > (GLOBAL_SCALE * g_MatrixMap->m_Size.y))
            return;
    }

    for (int i = 0; i < m_UnitCnt; i++) {
        if (m_Unit[i].u1.s1.m_ShadowStencil) {
            m_Unit[i].u1.s1.m_ShadowStencil->Render(m_Unit[i].m_Matrix);
        }
    }
    if (m_DecorShadow)
        m_DecorShadow->Render(m_DecorHeadMatrix);
}

void CMatrixRobot::DrawShadowProj(void) {
    DTRACE();
    if (!m_ShadowProj)
        return;

    D3DXMATRIX m = g_MatrixMap->GetIdentityMatrix();
    m._41 = m_ShadowProj->GetDX();
    m._42 = m_ShadowProj->GetDY();
    ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &m));

    m_ShadowProj->Render();
}

bool CMatrixRobot::CalcBounds(D3DXVECTOR3 &minv, D3DXVECTOR3 &maxv) {
    if (m_UnitCnt == 0)
        return true;
    DCP();

    int delta = abs(m_CalcBoundsLastTime - g_MatrixMap->GetTime());
    if (delta < 100) {
        minv = m_CalcBoundMin;
        maxv = m_CalcBoundMax;
        return false;
    }

    DCP();

    RNeed(MR_Matrix | MR_Graph);
    DCP();

    D3DXVECTOR3 bminout, bmaxout;

    minv.x = 1e30f;
    minv.y = 1e30f;
    minv.z = 1e30f;
    maxv.x = -1e30f;
    maxv.y = -1e30f;
    maxv.z = -1e30f;

    for (int u = 0; u < m_UnitCnt; ++u) {
        int cnt = 1;  // m_Unit[u].m_Graph->VO()->GetFramesCnt();
        for (int i = 0; i < cnt; ++i) {
            m_Unit[u].m_Graph->VO()->GetBound(i, m_Unit[u].m_Matrix, bminout, bmaxout);

            minv.x = std::min(minv.x, bminout.x);
            minv.y = std::min(minv.y, bminout.y);
            minv.z = std::min(minv.z, bminout.z);
            maxv.x = std::max(maxv.x, bmaxout.x);
            maxv.y = std::max(maxv.y, bmaxout.y);
            maxv.z = std::max(maxv.z, bmaxout.z);
        }
    }
    DCP();

    m_CalcBoundMin = minv;
    m_CalcBoundMax = maxv;
    m_CalcBoundsLastTime = g_MatrixMap->GetTime();

    DCP();

    return false;

    /*	RNeed(MR_Graph|MR_Matrix);

        SVOFrame *f = m_Unit[0].m_Graph->VO()->FrameGet(0);
        minv.x = f->m_MinX;
        minv.y = f->m_MinY;
        maxv.x = f->m_MaxX;
        maxv.y = f->m_MaxY;

        for (int u = 0; u<m_UnitCnt; ++u)
        {
            int cnt = m_Unit[u].m_Graph->VO()->Header()->m_FrameCnt;
            for (int i = 1; i<cnt; ++i)
            {
                SVOFrame *f = m_Unit[u].m_Graph->VO()->FrameGet(i);

                minv.x = min(minv.x,f->m_MinX);
                minv.y = min(minv.y,f->m_MinY);
                maxv.x = max(maxv.x,f->m_MaxX);
                maxv.y = max(maxv.y,f->m_MaxY);
            }
        }

        return false;*/
}

bool CMatrixRobot::Carry(CMatrixFlyer *cargo, bool quick_connect) {
    DTRACE();

    // if (side_index < 0)
    //{
    //    if (!g_MatrixMap->PlaceIsEmpty(m_Unit[0].m_Kind, 4, int(m_PosX / GLOBAL_SCALE), int(m_PosY / GLOBAL_SCALE)))
    //    {
    //        return false;
    //    }
    //    }

    if (m_CurrState == ROBOT_CARRYING) {
        CMatrixRobot *r = m_CargoFlyer->GetCarryingRobot();
        if (r != this) {
            if (!r->Carry(NULL))
                return false;
        }
        m_CargoFlyer->GetCarryData()->m_Robot = NULL;
        // m_CargoFlyer->SetAlt(FLYER_ALT_EMPTY);
        if (m_CargoFlyer->GetCarryData()->m_RobotElevatorField != NULL) {
#ifdef _DEBUG
            g_MatrixMap->SubEffect(DEBUG_CALL_INFO, m_CargoFlyer->GetCarryData()->m_RobotElevatorField);
#else
            g_MatrixMap->SubEffect(m_CargoFlyer->GetCarryData()->m_RobotElevatorField);
#endif

            m_CargoFlyer->GetCarryData()->m_RobotElevatorField = NULL;
        }
    }
    if (cargo == NULL) {
        // if (m_CurrState == ROBOT_MUST_DIE) return true;
        m_CargoFlyer = nullptr;
        m_CurrState = ROBOT_FALLING;
        m_Velocity = D3DXVECTOR3(0, 0, 0);
        m_FallingSpeed = 0;
        JoinToGroup();
        return true;
    }
    if (cargo->CarryingRobot()) {
        cargo->GetCarryingRobot()->Carry(NULL);
    }

    m_CargoFlyer = cargo;
    m_CurrState = ROBOT_CARRYING;
    SwitchAnimation(ANIMATION_OFF);

    cargo->GetCarryData()->m_Robot = this;
    cargo->GetCarryData()->m_RobotForward = m_Forward;
    D3DXVec3Normalize(&cargo->GetCarryData()->m_RobotUp, (D3DXVECTOR3 *)&m_Core->m_Matrix._31);
    cargo->GetCarryData()->m_RobotUpBack = D3DXVECTOR3(0, 0, 0);

    *((D3DXVECTOR2 *)&cargo->GetCarryData()->m_RobotForward) =
            RotatePoint(*(D3DXVECTOR2 *)&m_Forward, -cargo->GetAngle());
    cargo->GetCarryData()->m_RobotForward.z = m_Forward.z;

    cargo->GetCarryData()->m_RobotAngle = cargo->GetAngle();
    // cargo->SetAlt(FLYER_ALT_CARRYING);
    cargo->GetCarryData()->m_RobotElevatorField = NULL;
    // cargo->GetCarryData()->m_RobotQuickConnect = quick_connect;
    cargo->GetCarryData()->m_RobotMassFactor = quick_connect ? 1.0f : 0;

    UnjoinGroup();
    ClearSelection();
    return true;
}

void CMatrixRobot::ClearSelection(void) {
    if (g_MatrixMap->GetPlayerSide()->m_CurrSel == ROBOT_SELECTED
        && g_MatrixMap->GetPlayerSide()->m_ActiveObject == this)
    {
        g_MatrixMap->GetPlayerSide()->Select(NOTHING, NULL);
    }
}

void CMatrixRobot::SwitchAnimation(EAnimation a) {
    if (a != m_Animation) {
        RChange(MR_Matrix | MR_ShadowStencil | MR_ShadowProjTex);
    }

    if (a == ANIMATION_ROTATE && (m_Speed != 0))
        return;
    if (a != ANIMATION_OFF) {
        if ((m_CurrState == ROBOT_DIP) || (m_CurrState == ROBOT_CARRYING) || IsShorted())
            return;
        if (a != m_Animation) {
            for (int i = 0; i < m_UnitCnt; ++i) {
                m_Unit[i].u1.s1.m_NextAnimTime = float(g_MatrixMap->GetTime());
            }
        }
    }
    if (a == ANIMATION_MOVE) {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_MOVING_BACK);

        if (m_Animation == ANIMATION_STAY || m_Animation == ANIMATION_ENDMOVE || m_Animation == ANIMATION_OFF ||
            m_Animation == ANIMATION_ROTATE || m_Animation == ANIMATION_MOVE_BACK ||
            m_Animation == ANIMATION_ENDMOVE_BACK || m_Animation == ANIMATION_BEGINMOVE_BACK) {
            m_Animation = ANIMATION_BEGINMOVE;
            if (m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_BEGIN_MOVE, 0)) {
                m_Animation = ANIMATION_MOVE;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_MOVE);

                if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC)
                    FirstLinkPneumatic();
            }
        }
        else if (m_Animation == ANIMATION_BEGINMOVE) {
            if (m_Unit[0].m_Graph->IsAnimEnd()) {
                m_Animation = ANIMATION_MOVE;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_MOVE);

                if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC)
                    FirstLinkPneumatic();
            }
        }
    }
    else if (a == ANIMATION_MOVE_BACK) {
        if (m_Animation == ANIMATION_STAY || m_Animation == ANIMATION_ENDMOVE || m_Animation == ANIMATION_OFF ||
            m_Animation == ANIMATION_ROTATE || m_Animation == ANIMATION_BEGINMOVE ||
            m_Animation == ANIMATION_ENDMOVE_BACK || m_Animation == ANIMATION_MOVE) {
            m_Animation = ANIMATION_BEGINMOVE_BACK;
            if (m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_BEGIN_MOVE_BACK, 0)) {
                m_Animation = ANIMATION_MOVE_BACK;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_MOVE_BACK);
                SETFLAG(m_ObjectState, ROBOT_FLAG_MOVING_BACK);

                if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC)
                    FirstLinkPneumatic();
            }
        }
        else if (m_Animation == ANIMATION_BEGINMOVE_BACK) {
            if (m_Unit[0].m_Graph->IsAnimEnd()) {
                m_Animation = ANIMATION_MOVE_BACK;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_MOVE_BACK);
                SETFLAG(m_ObjectState, ROBOT_FLAG_MOVING_BACK);

                if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC)
                    FirstLinkPneumatic();
            }
        }
    }
    else if (a == ANIMATION_STAY) {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_MOVING_BACK);
        if (m_Animation == ANIMATION_MOVE || m_Animation == ANIMATION_BEGINMOVE) {
            m_Animation = ANIMATION_ENDMOVE;
            if (m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_END_MOVE, 0)) {
                m_Animation = ANIMATION_STAY;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_STAY);
            }
        }
        else if (m_Animation == ANIMATION_ENDMOVE) {
            if (m_Unit[0].m_Graph->IsAnimEnd()) {
                m_Animation = ANIMATION_STAY;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_STAY);
            }
        }
        else if (m_Animation == ANIMATION_MOVE_BACK || m_Animation == ANIMATION_BEGINMOVE_BACK) {
            m_Animation = ANIMATION_ENDMOVE_BACK;
            if (m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_END_MOVE_BACK, 0)) {
                m_Animation = ANIMATION_STAY;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_STAY);
            }
        }
        else if (m_Animation == ANIMATION_ENDMOVE_BACK) {
            if (m_Unit[0].m_Graph->IsAnimEnd()) {
                m_Animation = ANIMATION_STAY;
                m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_STAY);
            }
        }
        else if (m_Animation == ANIMATION_ROTATE || m_Animation == ANIMATION_OFF) {
            m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_STAY);
            m_Animation = ANIMATION_STAY;
        }
    }
    else if (a == ANIMATION_ROTATE) {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_MOVING_BACK);
        if (m_Animation != ANIMATION_ROTATE) {
            m_Unit[0].m_Graph->SetAnimByName(ANIMATION_NAME_ROTATE);
            m_Animation = ANIMATION_ROTATE;
        }
    }
    else {
        m_Animation = a;
    }
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////

SPneumaticData *CMatrixRobot::m_Pneumaic;

int g_fcnt;

std::optional<BattleSnapshot::RobotPose> CMatrixRobot::CaptureSnapshotPose() const {
    using namespace BattleSnapshot;
    if (m_CurrState == ROBOT_DIP || m_UnitCnt <= 0 || m_UnitCnt > MR_MAXUNIT) return std::nullopt;
    const bool cached = std::abs(std::int64_t(m_CalcBoundsLastTime) - g_MatrixMap->GetTime()) < 100;
    const bool linked = FLAG(m_ObjectState, ROBOT_FLAG_LINKED);
    const D3DXVECTOR3 zero(0, 0, 0);
    RobotPose pose{m_Core->m_Matrix, m_Core->m_IMatrix, GetGeoCenter(),
                   cached ? m_CalcBoundMin : zero, cached ? m_CalcBoundMax : zero,
                   linked ? m_ChassisData.u1.s4.m_LinkPos : D3DXVECTOR2(0, 0),
                   GetRadius(), static_cast<const CMatrixRobotAI *>(this)->GetMaxSpeed(),
                   m_Animation, cached ? m_CalcBoundsLastTime : -1,
                   linked ? m_ChassisData.u1.s4.m_LinkPrevFrame : 0, m_TimeWithBase,
                   m_RChange & robot_pose_dirty, m_ObjectState & robot_pose_flags, {}};
    for (int i = 0; i < m_UnitCnt; ++i) {
        const auto &unit = m_Unit[i];
        if (!unit.m_Graph) return std::nullopt;
        pose.units.push_back({unit.m_Matrix, unit.u1.s1.m_IMatrix, unit.m_Graph->GetState(),
                              unit.u1.s1.m_Angle, unit.u1.s1.m_NextAnimTime});
    }
    if (!valid_robot_pose(pose)) return std::nullopt;
    return pose;
}

bool CMatrixRobot::RestoreSnapshotPose(const BattleSnapshot::RobotPose &pose) {
    using namespace BattleSnapshot;
    if (!valid_robot_pose(pose) || pose.units.size() != std::size_t(m_UnitCnt) ||
        (pose.bounds_time >= 0 && (pose.bounds_time > g_MatrixMap->GetTime() ||
                                   g_MatrixMap->GetTime() - pose.bounds_time >= 100)))
        return false;
    const bool linked = FLAG(pose.flags, ROBOT_FLAG_LINKED);
    if (linked && (m_Unit[0].u1.s1.m_Kind != RUK_CHASSIS_PNEUMATIC || !m_Pneumaic ||
                   pose.linked_frame < 0 || pose.linked_frame >= g_fcnt))
        return false;
    for (int i = 0; i < m_UnitCnt; ++i) {
        const auto &a = pose.units[i].animation;
        auto *model = m_Unit[i].m_Graph ? m_Unit[i].m_Graph->VO() : nullptr;
        if (!model || a.anim >= model->GetAnimCount() || a.frame >= model->GetAnimFramesCount(a.anim) ||
            a.vo_frame >= model->GetFramesCnt() || a.vo_frame != model->GetAnimFrameIndex(a.anim, a.frame))
            return false;
    }
    m_Core->m_Matrix = pose.matrix;
    m_Core->m_IMatrix = pose.inverse;
    m_Core->m_GeoCenter = pose.center;
    m_Core->m_Radius = pose.radius;
    m_CalcBoundsLastTime = pose.bounds_time < 0 ? g_MatrixMap->GetTime() - 101 : pose.bounds_time;
    m_CalcBoundMin = pose.bounds_min;
    m_CalcBoundMax = pose.bounds_max;
    m_Animation = static_cast<EAnimation>(pose.animation);
    m_RChange = (m_RChange & ~robot_pose_dirty) | pose.dirty_transform;
    m_ObjectState = (m_ObjectState & ~robot_pose_flags) | pose.flags;
    m_TimeWithBase = pose.base_time;
    AsRobot()->SetMaxSpeed(pose.max_speed);
    if (linked) {
        m_ChassisData.u1.s4.m_LinkPos = pose.linked_foot;
        m_ChassisData.u1.s4.m_LinkPrevFrame = pose.linked_frame;
    }
    for (int i = 0; i < m_UnitCnt; ++i) {
        auto &unit = m_Unit[i];
        const auto &part = pose.units[i];
        unit.m_Matrix = part.matrix;
        unit.u1.s1.m_IMatrix = part.inverse;
        unit.u1.s1.m_Angle = part.angle;
        unit.u1.s1.m_NextAnimTime = part.next_animation_time;
        unit.m_Graph->SetState(part.animation);
    }
    return true;
}

void CMatrixRobot::LinkPneumatic(void) {
    if (!FLAG(m_ObjectState, ROBOT_FLAG_LINKED))
        return;  // never linked
    if (!m_Unit[0].m_Graph->IsAnim(ANIMATION_NAME_MOVE) && !m_Unit[0].m_Graph->IsAnim(ANIMATION_NAME_MOVE_BACK))
        return;

    int vof = m_Unit[0].m_Graph->GetFrame();
    int vof_add = 0;

    if (FLAG(m_ObjectState, ROBOT_FLAG_MOVING_BACK)) {
        // reverse linking
        vof_add = g_fcnt;
    }

    const int distance = TickProgress::frame_distance(m_ChassisData.u1.s4.m_LinkPrevFrame, vof, g_fcnt);
    if (!m_Pneumaic || distance < 0) {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_LINKED);
        return;
    }
    for (int remaining = distance; remaining > 0; --remaining) {
        if (m_Pneumaic[m_ChassisData.u1.s4.m_LinkPrevFrame + vof_add].newlink) {
            D3DXVec2TransformCoord(&m_ChassisData.u1.s4.m_LinkPos,
                                   &m_Pneumaic[m_ChassisData.u1.s4.m_LinkPrevFrame + vof_add].other_foot, &m_Core->m_Matrix);

            int x = TruncFloat(m_ChassisData.u1.s4.m_LinkPos.x * INVERT(GLOBAL_SCALE));
            int y = TruncFloat(m_ChassisData.u1.s4.m_LinkPos.y * INVERT(GLOBAL_SCALE));
            SMatrixMapUnit *mu = g_MatrixMap->UnitGetTest(x, y);
            if (mu && mu->IsLand() && !mu->IsBridge()) {
                float ang = (float)atan2(-m_Forward.x, m_Forward.y);
                CMatrixEffect::CreateLandscapeSpot(NULL, m_ChassisData.u1.s4.m_LinkPos, ang, 1.0f, SPOT_SOLE_PNEUMATIC);
            }
        }
        ++m_ChassisData.u1.s4.m_LinkPrevFrame;
        if (m_ChassisData.u1.s4.m_LinkPrevFrame >= g_fcnt)
            m_ChassisData.u1.s4.m_LinkPrevFrame = 0;
    }

    if (m_CurrState != ROBOT_CARRYING && !FLAG(m_ObjectState, ROBOT_FLAG_COLLISION)) {
        D3DXMATRIX m;
        D3DXVECTOR3 tmp_forward, up, side;

        // D3DXVec3Normalize(&up, (D3DXVECTOR3*)&m_Unit[0].m_Matrix._31);
        D3DXVec3Normalize(&up, (D3DXVECTOR3 *)&m_Core->m_Matrix._31);
        // g_MatrixMap->GetNormal(&up, m_PosX,m_PosY);
        D3DXVec3Cross(&side, &m_Forward, &up);
        D3DXVec3Normalize(&side, &side);
        D3DXVec3Cross(&tmp_forward, &up, &side);

        m._11 = side.x;
        m._12 = side.y;
        m._13 = side.z;
        m._14 = 0;
        m._21 = tmp_forward.x;
        m._22 = tmp_forward.y;
        m._23 = tmp_forward.z;
        m._24 = 0;
        m._31 = up.x;
        m._32 = up.y;
        m._33 = up.z;
        m._34 = 0;
        m._41 = m_PosX;
        m._42 = m_PosY;
        m._43 = Z_From_Pos();
        m._44 = 1;

        D3DXVECTOR2 curlink;
        D3DXVec2TransformCoord(&curlink, &m_Pneumaic[vof + vof_add].foot, &m);

        curlink -= m_ChassisData.u1.s4.m_LinkPos;

        m_PosX -= curlink.x;
        m_PosY -= curlink.y;
    }
}

void CMatrixRobot::FirstLinkPneumatic(void) {
    if (!m_Unit[0].m_Graph->IsAnim(ANIMATION_NAME_MOVE) && !m_Unit[0].m_Graph->IsAnim(ANIMATION_NAME_MOVE_BACK))
        return;

    const int frame = m_Unit[0].m_Graph->GetFrame();
    if (!m_Pneumaic || frame < 0 || frame >= g_fcnt) {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_LINKED);
        return;
    }
    SETFLAG(m_ObjectState, ROBOT_FLAG_LINKED);

    D3DXMATRIX m;
    D3DXVECTOR3 tmp_forward, up, side;

    // D3DXVec3Normalize(&up, (D3DXVECTOR3*)&m_Unit[0].m_Matrix._31);
    D3DXVec3Normalize(&up, (D3DXVECTOR3 *)&m_Core->m_Matrix._31);
    // g_MatrixMap->GetNormal(&up, m_PosX,m_PosY);
    D3DXVec3Cross(&side, &m_Forward, &up);
    D3DXVec3Normalize(&side, &side);
    D3DXVec3Cross(&tmp_forward, &up, &side);

    m._11 = side.x;
    m._12 = side.y;
    m._13 = side.z;
    m._14 = 0;
    m._21 = tmp_forward.x;
    m._22 = tmp_forward.y;
    m._23 = tmp_forward.z;
    m._24 = 0;
    m._31 = up.x;
    m._32 = up.y;
    m._33 = up.z;
    m._34 = 0;
    m._41 = m_PosX;
    m._42 = m_PosY;
    m._43 = Z_From_Pos();
    m._44 = 1;

    const int offset = FLAG(m_ObjectState, ROBOT_FLAG_MOVING_BACK) ? g_fcnt : 0;
    D3DXVec2TransformCoord(&m_ChassisData.u1.s4.m_LinkPos, &m_Pneumaic[frame + offset].foot, &m);
    m_ChassisData.u1.s4.m_LinkPrevFrame = frame;
}

void CMatrixRobot::BuildPneumaticData(CVectorObject *vo) {
    DestroyPneumaticData();
    int moveanim = vo->GetAnimByName(ANIMATION_NAME_MOVE);
    const int back = vo->GetAnimByName(ANIMATION_NAME_MOVE_BACK);
    if (moveanim < 0 || back < 0) return;
    // Both halves of the foot table use the same stride.
    g_fcnt = vo->GetAnimFramesCount(moveanim);
    if (g_fcnt <= 0 || vo->GetAnimFramesCount(back) != g_fcnt ||
        std::size_t(g_fcnt) > SIZE_MAX / (2 * sizeof(SPneumaticData))) return;

    if (!vo->GetMatrixById(0, 2) || !vo->GetMatrixById(0, 3)) return;
    m_Pneumaic = (SPneumaticData *)HAlloc(sizeof(SPneumaticData) * g_fcnt * 2, g_MatrixHeap);

    {
        int leftf = -1;
        int ritef = -1;

        float maxl = -100;
        float maxr = -100;

        for (int i = 0; i < g_fcnt; ++i) {
            int frame = vo->GetAnimFrameIndex(moveanim, i);

            const D3DXMATRIX *ml = vo->GetMatrixById(frame, 2);
            const D3DXMATRIX *mr = vo->GetMatrixById(frame, 3);

            if (ml->_42 > maxl) {
                maxl = ml->_42;
                leftf = i;
            }

            if (mr->_42 > maxr) {
                maxr = mr->_42;
                ritef = i;
            }
        }

        int prev = (leftf < ritef) ? 3 : 2;
        for (int i = 0; i < g_fcnt; ++i) {
            // if (i==fcnt)
            //{
            //    // check first frame of animation (may be it looped with last frame)
            //    fcnt = 0;
            //    i = 0;
            //}

            int frame = vo->GetAnimFrameIndex(moveanim, i);

            const D3DXMATRIX *ml = vo->GetMatrixById(frame, 2);
            const D3DXMATRIX *mr = vo->GetMatrixById(frame, 3);

            int newv = prev;

            if (i == leftf)
                newv = 2;
            else if (i == ritef)
                newv = 3;

            if (newv == 2) {
                m_Pneumaic[i].newlink = prev != newv;
                prev = newv;
                if (m_Pneumaic[i].newlink) {
                    m_Pneumaic[i].other_foot.x = ml->_41;
                    m_Pneumaic[i].other_foot.y = ml->_42;

                    m_Pneumaic[i].foot.x = mr->_41;
                    m_Pneumaic[i].foot.y = mr->_42;
                }
                else {
                    m_Pneumaic[i].foot.x = ml->_41;
                    m_Pneumaic[i].foot.y = ml->_42;
                }
            }
            else {
                m_Pneumaic[i].newlink = prev != 3;
                prev = newv;
                if (m_Pneumaic[i].newlink) {
                    m_Pneumaic[i].other_foot.x = mr->_41;
                    m_Pneumaic[i].other_foot.y = mr->_42;

                    m_Pneumaic[i].foot.x = ml->_41;
                    m_Pneumaic[i].foot.y = ml->_42;
                }
                else {
                    m_Pneumaic[i].foot.x = mr->_41;
                    m_Pneumaic[i].foot.y = mr->_42;
                }
            }
        }
    }

    // back
    {
        int leftf = -1;
        int ritef = -1;

        float maxl = 100;
        float maxr = 100;

        moveanim = back;

        for (int i = 0; i < g_fcnt; ++i) {
            int frame = vo->GetAnimFrameIndex(moveanim, i);

            const D3DXMATRIX *ml = vo->GetMatrixById(frame, 2);
            const D3DXMATRIX *mr = vo->GetMatrixById(frame, 3);

            if (ml->_42 < maxl) {
                maxl = ml->_42;
                leftf = i;
            }

            if (mr->_42 < maxr) {
                maxr = mr->_42;
                ritef = i;
            }
        }

        int prev = (leftf < ritef) ? 3 : 2;
        for (int i = 0; i < g_fcnt; ++i) {
            // if (i==fcnt)
            //{
            //    // check first frame of animation (may be it looped with last frame)
            //    fcnt = 0;
            //    i = 0;
            //}

            int frame = vo->GetAnimFrameIndex(moveanim, i);

            const D3DXMATRIX *ml = vo->GetMatrixById(frame, 2);
            const D3DXMATRIX *mr = vo->GetMatrixById(frame, 3);

            int newv = prev;

            if (i == leftf)
                newv = 2;
            else if (i == ritef)
                newv = 3;

            if (newv == 2) {
                m_Pneumaic[i + g_fcnt].newlink = prev != newv;
                prev = newv;
                if (m_Pneumaic[i + g_fcnt].newlink) {
                    m_Pneumaic[i + g_fcnt].other_foot.x = ml->_41;
                    m_Pneumaic[i + g_fcnt].other_foot.y = ml->_42;

                    m_Pneumaic[i + g_fcnt].foot.x = mr->_41;
                    m_Pneumaic[i + g_fcnt].foot.y = mr->_42;
                }
                else {
                    m_Pneumaic[i + g_fcnt].foot.x = ml->_41;
                    m_Pneumaic[i + g_fcnt].foot.y = ml->_42;
                }
            }
            else {
                m_Pneumaic[i + g_fcnt].newlink = prev != 3;
                prev = newv;
                if (m_Pneumaic[i + g_fcnt].newlink) {
                    m_Pneumaic[i + g_fcnt].other_foot.x = mr->_41;
                    m_Pneumaic[i + g_fcnt].other_foot.y = mr->_42;

                    m_Pneumaic[i + g_fcnt].foot.x = ml->_41;
                    m_Pneumaic[i + g_fcnt].foot.y = ml->_42;
                }
                else {
                    m_Pneumaic[i + g_fcnt].foot.x = mr->_41;
                    m_Pneumaic[i + g_fcnt].foot.y = mr->_42;
                }
            }
        }
    };
}
void CMatrixRobot::DestroyPneumaticData(void) {
    if (m_Pneumaic) {
        HFree(m_Pneumaic, g_MatrixHeap);
        m_Pneumaic = nullptr;
    }
}

bool CMatrixRobot::InRect(const CRect &rect) const {
    if (m_CurrState == ROBOT_DIP)
        return false;

    D3DXVECTOR3 dir;
    g_MatrixMap->m_Camera.CalcPickVector(CPoint(rect.left, rect.top), dir);
    if (Pick(g_MatrixMap->m_Camera.GetFrustumCenter(), dir, NULL))
        return true;

    D3DXMATRIX s, t;
    SEVH_data d;

    t = g_MatrixMap->m_Camera.GetViewMatrix() * g_MatrixMap->m_Camera.GetProjMatrix();
    D3DXMatrixScaling(&s, float(g_ScreenX / 2), float(-g_ScreenY / 2), 1);
    s._41 = s._11;
    s._42 = float(g_ScreenY / 2);
    t *= s;
    d.rect = &rect;

    for (int i = 0; i < m_UnitCnt; ++i) {
        if (m_Unit[i].m_Graph) {
            d.found = false;
            d.m = m_Unit[i].m_Matrix * t;
            m_Unit[i].m_Graph->EnumFrameVerts(EnumVertsHandler, (uintptr_t)&d);
            if (d.found)
                return true;
        }
    }

    g_MatrixMap->m_Camera.CalcPickVector(CPoint(rect.left, rect.bottom), dir);
    if (Pick(g_MatrixMap->m_Camera.GetFrustumCenter(), dir, NULL))
        return true;

    g_MatrixMap->m_Camera.CalcPickVector(CPoint(rect.right, rect.top), dir);
    if (Pick(g_MatrixMap->m_Camera.GetFrustumCenter(), dir, NULL))
        return true;

    g_MatrixMap->m_Camera.CalcPickVector(CPoint(rect.right, rect.bottom), dir);
    if (Pick(g_MatrixMap->m_Camera.GetFrustumCenter(), dir, NULL))
        return true;

    return false;
}

// Set Robots's rotation around local Z-axis(points up and a.k.a. roll) to some value in radians.
inline void CMatrixRobot::SetRotationZ(float roll_angle) {
    this->m_Forward.x = -sin(roll_angle);
    this->m_Forward.y = cos(roll_angle);
}
