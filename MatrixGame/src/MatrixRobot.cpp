// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include <new>
#include "SimProfile.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

#include "MatrixRobot.hpp"
#include "BattleSnapshotRobot.hpp"
#include "BattleSnapshotWreck.hpp"
#include <memory>
#include "BattleSnapshotCombat.hpp"
#include "Commands.hpp"
#include "DelayedDamage.hpp"
#include "Mods.hpp"
#include "ModHooks.hpp"
#include "Shooter.hpp"
#include "MatrixObjectBuilding.hpp"
#include "Logic/MatrixRule.h"
#include "MatrixObjectCannon.hpp"
#include "MatrixFlyer.hpp"
#include "Interface/CInterface.h"
#include "Interface/CConstructor.h"

#include "Effects/MatrixEffectShleif.hpp"
#include "Effects/MatrixEffectElevatorField.hpp"
#include "Effects/MatrixEffectSelection.hpp"
#include "Effects/MatrixEffectExplosion.hpp"

#include <input.hpp>
#include "SimLab.hpp"

#include <bit>
#include <format>
#include <stupid_logger.hpp>

namespace {

using Input::isKeyPressed;

constexpr int move_after_yield = 1;

bool PreciseMove(int mode) {
    const auto &mods = Mods::switches();
    return (mods.friendly_yield || mods.formations) && mode == move_after_yield;
}

struct YieldPlace {
    CPoint cell;
    bool retreat;
};

std::optional<YieldPlace> FindYieldPlace(CMatrixRobotAI &robot, const CMatrixRobotAI &requester,
                                         const D3DXVECTOR2 &direction, bool can_retreat, bool retry = false);

} // namespace

size_t CMatrixRobotAI::nextUID{0};
size_t CMatrixRobotAI::nextCollisionId{0};

void SWeaponRepairData::Release(void) {
    m_b0.Release();
    m_b1.Release();
    m_bl.Release();
    HFree(this, g_MatrixHeap);
}

void SWeaponRepairData::Draw(bool now) {
    if (!FLAG(m_Flags, CAN_BE_DRAWN))
        return;

    BYTE a = g_MatrixMap->IsPaused() ? 240 : (BYTE(FRND(128) + 128));

    m_bl.SetAlpha(a);
    m_b0.SetAlpha(a);
    m_b1.SetAlpha(a);

    D3DXVECTOR3 p0, p1;
    D3DXVECTOR3 tocam;
    tocam = (now ? g_MatrixMap->m_Camera.GetDrawNowFC() : g_MatrixMap->m_Camera.GetFrustumCenter()) - m_pos0;
    D3DXVec3Normalize(&tocam, &tocam);
    p0 = m_pos0 + tocam * m_Lift;

    tocam = (now ? g_MatrixMap->m_Camera.GetDrawNowFC() : g_MatrixMap->m_Camera.GetFrustumCenter()) - m_pos1;
    D3DXVec3Normalize(&tocam, &tocam);
    p1 = m_pos1 + tocam * m_Lift;

    m_bl.SetPos(p0, p1);
    m_b0.SetPos(p0);
    m_b1.SetPos(p1);

    if (now) {
        CVectorObject::DrawEnd();

        m_bl.DrawNow(g_MatrixMap->m_Camera.GetDrawNowFC());
        m_b0.DrawNow(g_MatrixMap->m_Camera.GetDrawNowIView());
        m_b1.DrawNow(g_MatrixMap->m_Camera.GetDrawNowIView());
    }
    else {
        m_bl.AddToDrawQueue();
        m_b0.Sort(g_MatrixMap->m_Camera.GetViewInversedMatrix());
        m_b1.Sort(g_MatrixMap->m_Camera.GetViewInversedMatrix());
    }
}

void SWeaponRepairData::Update(SMatrixRobotUnit *unit) {
    const D3DXMATRIX *m0 = unit->m_Graph->GetMatrixById(1);
    const D3DXMATRIX *m1 = unit->m_Graph->GetMatrixById(2);

    D3DXVECTOR3 p0, p1;
    D3DXVec3TransformCoord(&p0, (D3DXVECTOR3 *)&m0->_41, &unit->m_Matrix);
    D3DXVec3TransformCoord(&p1, (D3DXVECTOR3 *)&m1->_41, &unit->m_Matrix);
    Set(p0, p1);
}

void SWeaponRepairData::Set(const D3DXVECTOR3 &pos0, const D3DXVECTOR3 &pos1) {
    m_pos0 = pos0;
    m_pos1 = pos1;
    SETFLAG(m_Flags, SWeaponRepairData::CAN_BE_DRAWN);
}

SWeaponRepairData *SWeaponRepairData::Allocate(float end0, float end1, float width, float lift) {
    SWeaponRepairData *r = (SWeaponRepairData *)HAlloc(sizeof(SWeaponRepairData), g_MatrixHeap);

    new(&r->m_b0) CBillboard(TRACE_PARAM_CALL D3DXVECTOR3(-1000, -1000, -1000), end0, 0, 0xFFFFFFFF,
                                   CMatrixEffect::GetBBTexI(BBT_REPGLOWEND));
    new(&r->m_b1) CBillboard(TRACE_PARAM_CALL D3DXVECTOR3(-1000, -1000, -1000), end1, 0, 0xFFFFFFFF,
                                   CMatrixEffect::GetBBTexI(BBT_REPGLOWEND));
    new(&r->m_bl) CBillboardLine(TRACE_PARAM_CALL D3DXVECTOR3(-1000, -1000, -1000),
                                           D3DXVECTOR3(-1000, -1000, -1000), width, 0xFFFFFFFF,
                                           CMatrixEffect::GetBBTexI(BBT_REPGLOW));
    r->m_Lift = lift;
    RESETFLAG(r->m_Flags, SWeaponRepairData::CAN_BE_DRAWN);
    return r;
}

void SBotWeapon::PrepareRepair(void) {
    if (m_Unit) {
        ASSERT(m_Unit->u1.s1.m_WeaponRepairData == NULL);
        m_Unit->u1.s1.m_WeaponRepairData = SWeaponRepairData::Allocate();
    }
}

CMatrixRobotAI::CMatrixRobotAI()
  : CMatrixRobot()
#ifdef _DEBUG
    ,
    m_Ablaze(DEBUG_CALL_INFO)
#endif
{
    m_ColsWeight = 0;
    m_ColsWeight2 = 0;

    m_HaveRepair = 0;

    m_Strength = 0;

    m_GroupSpeed = 0.0f;
    m_ColSpeed = 100.0f;

    m_MapX = 0;
    m_MapY = 0;

    m_ZoneCur = -1;

    //	m_LowOrder=0;

    m_DesX = 0;
    m_DesY = 0;

    m_ZoneDes = -1;
    m_ZonePathNext = -1;
    m_ZonePathCnt = 0;
    m_ZonePath = NULL;

    m_MovePathCnt = 0;
    m_MovePathCur = 0;
    m_MovePathDist = 0;
    m_MovePathDistFollow = 0;
    m_MoveTestPos = D3DXVECTOR2(0, 0);
    m_MoveTestChange = 0;

    m_defHitPoint = Float2Int(m_HitPoint);
    m_nLastCollideFrame = 0;

    ZeroMemory(m_Weapons, sizeof(m_Weapons));
    m_WeaponsCnt = 0;

    m_WeaponDir = D3DXVECTOR3(0, 0, 0);
    m_OrdersInPool = 0;
    m_CaptureCandidatesCnt = 0;
    //    m_GatherPeriod          = 0;

    // m_FireTarget            = NULL;

    m_Group = 0;
    m_Team = -1;
    m_GroupLogic = -1;

    m_MaxFireDist = 0;
    m_MinFireDist = 0;
    m_RepairDist = 0.0f;

    m_CollAvoid = D3DXVECTOR3(0, 0, 0);

    m_Cols = 0;

    m_Selection = NULL;
    m_SyncMul = 0;

    m_BigTexture = NULL;
    m_MedTexture = NULL;
#ifdef USE_SMALL_TEXTURE_IN_ROBOT_ICON
    m_SmallTexture = NULL;
#endif

    m_CtrlGroup = 0;

    m_SoundChassis = SOUND_ID_EMPTY;

    m_PrevTurnSign = 1;
    m_HullRotCnt = 0;

    m_LastDelayDamageSide = 0;
}

CMatrixRobotAI::~CMatrixRobotAI() {
    ReleaseMe();
}

void CMatrixRobotAI::DIPTakt(float ms) {
    DTRACE();

    D3DXVECTOR3 *pos;
    D3DXMATRIX *mat;

    DecorHeadTakt(ms);  // the Reparator's head: drawn only, before the robot can be deleted
    bool del = true;
    for (int i = 0; i < m_UnitCnt; ++i) {
        if (m_Unit[i].u1.s2.m_TTL <= 0)
            continue;
        m_Unit[i].u1.s2.m_TTL -= ms;

        pos = &m_Unit[i].u1.s2.m_Pos;

        if (m_Unit[i].u1.s2.m_TTL <= 0) {
            // create explosive

            pos->z += 10;
            CMatrixEffect::CreateExplosion(*pos, ExplosionRobotBoomSmall, true);
            if (m_Unit[i].Smoke().effect) {
                ((CMatrixEffectSmoke *)m_Unit[i].Smoke().effect)->SetTTL(1000);
                m_Unit[i].Smoke().Unconnect();
            }

            continue;
        }

        del = false;

        if (IS_ZERO_VECTOR(m_Unit[i].u1.s2.m_Velocity)) {
            continue;
        }

        D3DXVECTOR3 oldpos = *pos;

        m_Unit[i].u1.s2.m_Velocity.z -= 0.0002f * ms;
        (*pos) += m_Unit[i].u1.s2.m_Velocity * ms;
        mat = &m_Unit[i].m_Matrix;

        D3DXVECTOR3 hitpos;
        CMatrixMapStatic *o = g_MatrixMap->Trace(&hitpos, oldpos, *pos, TRACE_ALL, this);
        if (o == TRACE_STOP_WATER) {
            // in water
            if (g_MatrixMap->GetZ(hitpos.x, hitpos.y) < WATER_LEVEL) {
                m_Unit[i].u1.s2.m_TTL = 0;
                CMatrixEffect::CreateKonusSplash(
                        hitpos, D3DXVECTOR3(0, 0, 1), 10, 5, FSRND(M_PI), 1000, true,
                        (CTextureManaged *)g_Cache->Get(CacheClass::TextureManaged, TEXTURE_PATH_SPLASH));
                if (m_Unit[i].Smoke().effect) {
                    ((CMatrixEffectSmoke *)m_Unit[i].Smoke().effect)->SetTTL(1000);
                    m_Unit[i].Smoke().Unconnect();
                }
            }
        }
        else if (o == TRACE_STOP_LANDSCAPE) {
            m_Unit[i].u1.s2.m_Velocity = D3DXVECTOR3(0, 0, 0);
            m_Unit[i].u1.s2.m_Pos = hitpos;

            SMatrixMapUnit *mu = g_MatrixMap->UnitGetTest(Float2Int(hitpos.x * INVERT(GLOBAL_SCALE)),
                                                          Float2Int(hitpos.y * INVERT(GLOBAL_SCALE)));
            if (mu == NULL || mu->m_Base != NULL) {
                m_Unit[i].u1.s2.m_TTL = 0;
            }
        }
        else if (IS_TRACE_STOP_OBJECT(o)) {
            o->Damage(WEAPON_DEBRIS, hitpos, m_Unit[i].u1.s2.m_Velocity, 0, NULL);
            m_Unit[i].u1.s2.m_TTL = 1;
        }

        // if (pos->z < 0) pos->z = 0;

        float time = float(g_MatrixMap->GetTime());

        D3DXMATRIX m0, m1(g_MatrixMap->GetIdentityMatrix()), m2(g_MatrixMap->GetIdentityMatrix());
        const D3DXVECTOR3 &pos1 = m_Unit[i].m_Graph->VO()->GetFrameGeoCenter(m_Unit[i].m_Graph->GetVOFrame());
        *(D3DXVECTOR3 *)&m1._41 = pos1;
        *(D3DXVECTOR3 *)&m2._41 = -pos1;
        D3DXMatrixRotationYawPitchRoll(&m0, m_Unit[i].u1.s2.m_dy * time, m_Unit[i].u1.s2.m_dp * time, m_Unit[i].u1.s2.m_dr * time);
        *mat = m2 * m0 * m1;

        mat->_41 = pos->x;
        mat->_42 = pos->y;
        mat->_43 = pos->z;

        if (m_Unit[i].Smoke().effect) {
            ((CMatrixEffectSmoke *)m_Unit[i].Smoke().effect)->SetPos(*pos);
        }
    }

    if (del) {
        g_MatrixMap->StaticDelete(this);
    }
}

struct RCData {
    D3DXVECTOR3 norm;
    CMatrixMapStatic *nearest;
    float neardist2;
};

static bool CollisionRobots(const D3DXVECTOR3 &center, CMatrixMapStatic *ms, uintptr_t user) {
    RCData *d = (RCData *)user;

    D3DXVECTOR3 v(center - ms->GetGeoCenter());
    float dist = D3DXVec3LengthSq(&v);
    if (dist < d->neardist2) {
        d->norm = v;
        d->neardist2 = dist;
        d->nearest = ms;
    }
    return true;
}

void CMatrixRobotAI::PauseTakt(int cms) {
    DTRACE();
    m_PB.Modify(100000.0f, 0);
    if (m_CurrState == ROBOT_DIP)
        return;
    if (m_ShowHitpointTime > 0) {
        m_ShowHitpointTime -= cms;
        if (m_ShowHitpointTime < 0)
            m_ShowHitpointTime = 0;
    }
}

bool CMatrixRobotAI::UsesParallelRepair() const {
    return Mods::switches().parallel_repair && m_CurrState == ROBOT_SUCCESSFULLY_BUILD &&
           g_MatrixMap->IsHumanSide(GetSide()) && !Driver();
}

std::uint64_t CMatrixRobotAI::OffensiveFireCount() const {
    std::uint64_t count = 0;
    for (int i = 0; i < m_WeaponsCnt; ++i) {
        const auto &weapon = m_Weapons[i];
        if (weapon.IsEffectPresent() && weapon.GetWeaponType() != WEAPON_REPAIR &&
            weapon.GetWeaponType() != WEAPON_BIGBOOM)
            count += static_cast<std::uint32_t>(weapon.m_Weapon->GetFireCount());
    }
    return count;
}

static CMatrixMapStatic *ParallelRepairPatient(CMatrixRobotAI &robot, const D3DXVECTOR3 &muzzle, float range) {
    struct Search {
        CMatrixMapStatic *patient;
        const CMatrixMapStatic *designated;
        D3DXVECTOR3 muzzle;
        float distance;
        int side;
        bool explicit_order;
    };
    const auto *side = g_MatrixMap->GetSideById(robot.GetSide());
    const int group = robot.GetGroupLogic();
    const bool explicit_order = group >= 0 && group < MAX_LOGIC_GROUP && side->m_PlayerGroup[group].Order() == mpo_Repair;
    Search search{nullptr, explicit_order ? side->m_PlayerGroup[group].m_Obj : nullptr, muzzle, POW2(range),
                  robot.GetSide(), explicit_order};
    g_MatrixMap->FindObjects(muzzle, range, 1.0f, TRACE_ROBOT | TRACE_CANNON | TRACE_BUILDING, &robot,
        [](const D3DXVECTOR3 &, CMatrixMapStatic *candidate, uintptr_t opaque) {
            auto &state = *reinterpret_cast<Search *>(opaque);
            if ((state.explicit_order && state.designated != candidate) || candidate->GetSide() != state.side ||
                !candidate->IsLive() || !candidate->NeedRepair())
                return true;
            const auto delta = candidate->GetGeoCenter() - state.muzzle;
            const float distance = D3DXVec3LengthSq(&delta);
            if (distance <= state.distance && (!state.patient || distance < state.distance ||
                                               candidate->GetSimId() < state.patient->GetSimId())) {
                state.patient = candidate;
                state.distance = distance;
            }
            return !state.explicit_order;
        }, reinterpret_cast<uintptr_t>(&search));
    return search.patient;
}

static std::optional<CPoint> FindFactoryCapturePlace(CMatrixRobotAI &robot, const CMatrixBuilding &factory) {
    auto &map = *g_MatrixMap;
    constexpr int size = ROBOT_MOVECELLS_PER_SIZE;
    constexpr int radius = int(CAPTURE_RADIUS / GLOBAL_SCALE_MOVE) + 1;
    const int chassis = robot.m_Unit[0].u1.s1.m_Kind - 1;
    // A capture can replace the exit order before the first movement tick updates the grid cell.
    robot.MapPosCalc();
    const CPoint origin(robot.GetMapPosX(), robot.GetMapPosY());
    const CPoint center(TruncFloat(factory.m_Pos.x / GLOBAL_SCALE_MOVE) - size / 2,
                        TruncFloat(factory.m_Pos.y / GLOBAL_SCALE_MOVE) - size / 2);
    const int start_zone = map.ZoneFindNear(chassis, origin.x, origin.y);
    if (start_zone < 0)
        return std::nullopt;
    std::vector<int> zone_path(map.m_RN.m_ZoneCnt);
    std::vector<int> reachable(map.m_RN.m_ZoneCnt, -1);
    reachable[start_zone] = 1;
    std::optional<CPoint> best;
    std::tuple<float, bool, int> best_score{std::numeric_limits<float>::max(), true,
                                           std::numeric_limits<int>::max()};
    for (int x = center.x - radius; x <= center.x + radius; ++x) {
        for (int y = center.y - radius; y <= center.y + radius; ++y) {
            const float dx = (x + size * .5f) * GLOBAL_SCALE_MOVE - factory.m_Pos.x;
            const float dy = (y + size * .5f) * GLOBAL_SCALE_MOVE - factory.m_Pos.y;
            if (dx * dx + dy * dy >= POW2(float(CAPTURE_RADIUS)) ||
                !map.PlaceIsEmpty(chassis, size, x, y, &robot))
                continue;
            const int zone = map.ZoneFindNear(chassis, x, y);
            if (zone < 0)
                continue;
            if (reachable[zone] < 0)
                reachable[zone] = map.FindPathInZone(chassis, start_zone, zone, nullptr, 0,
                                                     zone_path.data(), false) > 0;
            if (!reachable[zone])
                continue;
            const CPoint candidate(x, y);
            const std::tuple score{dx * dx + dy * dy,
                                   !map.CanMoveFromTo(chassis, size, origin.x, origin.y, x, y, nullptr),
                                   origin.Dist2(candidate)};
            if (score < best_score) {
                best = candidate;
                best_score = score;
            }
        }
    }
    return best;
}

static bool FactoryPadOccupied(CMatrixRobotAI &capturer, const CMatrixBuilding &factory) {
    bool occupied = false;
    constexpr float clearance = COLLIDE_BOT_R * 2.0f;
    g_MatrixMap->FindObjects(factory.m_Pos, clearance, 1, TRACE_ROBOT, &capturer,
        [](const D3DXVECTOR2 &center, CMatrixMapStatic *object, uintptr_t context) {
            const auto *robot = object->AsRobot();
            if (object->IsLiveRobot() &&
                POW2(robot->m_PosX - center.x) + POW2(robot->m_PosY - center.y) < POW2(clearance)) {
                *reinterpret_cast<bool *>(context) = true;
                return false;
            }
            return true;
        }, reinterpret_cast<uintptr_t>(&occupied));
    return occupied;
}

void CMatrixRobotAI::LogicTakt(int ms) {
    DTRACE();

    if (0) {
    do_animation:;
        DCP();

        if (fabs(m_Speed) <= 0.01f) {
            SwitchAnimation(ANIMATION_STAY);
        }
        else {
            bool mt = FindOrderLikeThat(ROT_MOVE_TO);
            if (!mt)
                mt = FindOrderLikeThat(ROT_CAPTURE_FACTORY);

            if (mt) {
                SwitchAnimation(ANIMATION_MOVE);
            }
            else if (FindOrderLikeThat(ROT_MOVE_TO_BACK)) {
                SwitchAnimation(ANIMATION_MOVE_BACK);
            }
        }

        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC) {
            DoAnimation(ms);
            LinkPneumatic();  // corrects pneumatic
        }
        return;
    }

    if (IsMustDie() && m_CurrState != ROBOT_DIP) {
        Damage(WEAPON_INSTANT_DEATH, GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
        return;
    }

    // A robot with a base (one just built, leaving its lift; or one capturing it) dies after 10 s with it, so that a
    // robot stuck on a lift frees the base. A capture held up longer (its lift kept from closing) killed the capturer;
    // the CaptureNoTimeout switch (the battle fixes mod) stops the count while the robot captures.
    const auto held = ModHooks::hooks().base_time_held;  // the battle fixes mod's
    if (GetBase() && !(Mods::switches().capture_no_timeout && held && held(*this))) {
        m_TimeWithBase += ms;
        if (m_TimeWithBase > 10000) {
            GetBase()->Close();
            m_TimeWithBase = 0;
            Damage(WEAPON_INSTANT_DEATH, GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
            return;
        }
    }

    if (m_ColsWeight)
        m_ColsWeight = std::max(0, m_ColsWeight - ms);
    if (m_ColsWeight2)
        m_ColsWeight2 = std::max(0, m_ColsWeight2 - ms);
    else
        GetEnv()->m_BadCoordCnt = 0;

    DCP();

    if (!g_MatrixMap->GetPlayerSide()->FindObjectInSelection(this)) {
        UnSelect();
    }

    m_SyncMul = (float)ms / (float)LOGIC_TAKT_PERIOD;
    MoveSelection();

    DCP();

#ifdef _SUB_BUG
    if (this == g_MatrixMap->GetPlayerSide()->GetArcadedObject()) {
        g_MatrixMap->m_DI.T(L"ms", std::wstring(ms));
    }
#endif

    m_PB.Modify(100000.0f, 0);
    if (m_CurrState == ROBOT_DIP) {
        DIPTakt(float(ms));
        return;
    }

    if (m_SelfRepair > 0 && m_HitPoint < m_HitPointMax) {
        m_HitPoint = std::min(m_HitPointMax, m_HitPoint + m_HitPointMax * m_SelfRepair * float(ms) * 0.00001f);
        m_PB.Modify(m_HitPoint * m_MaxHitPointInversed);
    }

    DCP();

    if (m_MiniMapFlashTime > 0) {
        m_MiniMapFlashTime -= ms;
    }

    if (m_ShowHitpointTime > 0) {
        m_ShowHitpointTime -= ms;
        if (m_ShowHitpointTime < 0)
            m_ShowHitpointTime = 0;
    }

    if (IsAblaze()) {
        DCP();

        if (m_Ablaze.effect == NULL) {
            CMatrixEffect::CreateShleif(&m_Ablaze);
        }

        // The visual trail may be absent on a restoring client or at the effect cap.
        while (g_MatrixMap->GetTime() > m_NextTimeAblaze) {
            m_NextTimeAblaze += OBJECT_ROBOT_ABLAZE_PERIOD_EFFECT;

            D3DXVECTOR3 dir, pos;
            float t;

            int cnt = 4;
            do {
                pos.x = m_Core->m_Matrix._41 + FSRND(m_Core->m_Radius);
                pos.y = m_Core->m_Matrix._42 + FSRND(m_Core->m_Radius);
                pos.z = m_Core->m_Matrix._43 + FRND(m_Core->m_Radius * 2);
                auto tmp = D3DXVECTOR3(m_Core->m_Matrix._41 - pos.x,
                                       m_Core->m_Matrix._42 - pos.y,
                                       m_Core->m_Matrix._43 - pos.z);
                D3DXVec3Normalize(&dir, &tmp);
            }
            while (!PickFull(pos, dir, &t) && (--cnt > 0));

            if (cnt > 0 && m_Ablaze.effect) {
                static_cast<CMatrixEffectShleif *>(m_Ablaze.effect)
                        ->AddFire(pos + dir * (t + 2), 100, 1500, 30, 2.5f, false, 1.0f / 35.0f);
            }

            for (int i = 0; i < OBJECT_ROBOT_ABLAZE_PERIOD_EFFECT; i += OBJECT_ROBOT_ABLAZE_PERIOD)
                if (Damage(WEAPON_ABLAZE, pos, dir, m_LastDelayDamageSide, NULL))
                    return;
        }
    }

    DCP();
    if (IsShorted()) {
        DCP();

        while (g_MatrixMap->GetTime() > m_NextTimeShorted) {
            m_NextTimeShorted += OBJECT_SHORTED_PERIOD;

            D3DXVECTOR3 d1, d2, dir, pos;
            float t;

            int cnt = 4;
            do {
                pos.x = m_Core->m_Matrix._41 + FSRND(m_Core->m_Radius);
                pos.y = m_Core->m_Matrix._42 + FSRND(m_Core->m_Radius);
                pos.z = m_Core->m_Matrix._43 + FRND(m_Core->m_Radius * 2);
                auto tmp = D3DXVECTOR3(m_Core->m_Matrix._41 - pos.x,
                                       m_Core->m_Matrix._42 - pos.y,
                                       m_Core->m_Matrix._43 - pos.z);
                D3DXVec3Normalize(&dir, &tmp);
            }
            while (!Pick(pos, dir, &t) && (--cnt > 0));
            if (cnt > 0) {
                d1 = pos + dir * t;
            }
            do {
                pos.x = m_Core->m_Matrix._41 + FSRND(m_Core->m_Radius);
                pos.y = m_Core->m_Matrix._42 + FSRND(m_Core->m_Radius);
                pos.z = m_Core->m_Matrix._43 + FRND(m_Core->m_Radius * 2);
                auto tmp = D3DXVECTOR3(m_Core->m_Matrix._41 - pos.x,
                                       m_Core->m_Matrix._42 - pos.y,
                                       m_Core->m_Matrix._43 - pos.z);
                D3DXVec3Normalize(&dir, &tmp);
            }
            while (!Pick(pos, dir, &t) && (--cnt > 0));
            if (cnt > 0) {
                d2 = pos + dir * t;
                CMatrixEffect::CreateShorted(d1, d2, FRND(400) + 100);
            }
            if (Damage(WEAPON_SHORTED, pos, dir, m_LastDelayDamageSide, NULL))
                return;
        }
    }

    DCP();

    if (IsCrazy()) {
        static int ppx = -1;
        static int ppy = -1;
        static int cnt = 0;
        if (ppx == m_MapX && ppy == m_MapY)
            cnt++;
        else {
            ppx = m_MapX;
            ppy = m_MapY;
        }

        if (cnt > 100 || (PLIsInPlace() && GetEnv()->GetEnemyCnt() <= 0)) {
            cnt = 0;
            ppx = m_MapX;
            ppy = m_MapY;
            // find new target :)

            CMatrixMapStatic *target = NULL;
            CMatrixMapStatic *ms = CMatrixMapStatic::GetFirstLogic();
            for (; ms; ms = ms->GetNextLogic()) {
                // if (ms->IsLiveBuilding() && !ms->IsBase())
                //{
                //    b = ms->AsBuilding();
                //    if (FRND(1) < 0.1f) break;
                //}
                if (ms->IsLiveRobot() && ms != this) {
                    target = ms;
                    if (g_MatrixMap->IsHumanSide(ms->GetSide()))
                        break;
                }
            }
            if (target == NULL) {
                MustDie();
                return;
            }

            SObjectCore *c = target->GetCore(DEBUG_CALL_INFO);
            CPoint pos(int(c->m_GeoCenter.x / GLOBAL_SCALE_MOVE), int(c->m_GeoCenter.y / GLOBAL_SCALE_MOVE));
            c->Release();

            SETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);

            CMatrixSideUnit *su = g_MatrixMap->GetSideById(m_Side);
            su->PGOrderAttack(su->RobotToLogicGroup(this), pos, target);

            RESETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);
        }
    }
    DCP();

    if (m_CurrState == ROBOT_FALLING) {
        DCP();

        float dtime = float(ms) * 0.013f;
        m_FallingSpeed += dtime;
        m_Core->m_Matrix._43 -= m_FallingSpeed * dtime;
        RChange(MR_Matrix | MR_ShadowProjGeom | MR_ShadowProjTex | MR_ShadowStencil);

        float z = Z_From_Pos();
        if (m_Core->m_Matrix._43 < z) {
            m_Core->m_Matrix._43 = z;
            m_CurrState = ROBOT_SUCCESSFULLY_BUILD;
            m_KeelWaterCount = 0;

            m_FallingSpeed = 0;

            CMatrixEffect::CreateDust(NULL, *(D3DXVECTOR2 *)&GetGeoCenter(), D3DXVECTOR2(0, 0), 3000);
            CMatrixEffect::CreateDust(NULL, *(D3DXVECTOR2 *)&GetGeoCenter(), D3DXVECTOR2(0, 0), 3000);
            CMatrixEffect::CreateDust(NULL, *(D3DXVECTOR2 *)&GetGeoCenter(), D3DXVECTOR2(0, 0), 3000);
            CMatrixEffect::CreateDust(NULL, *(D3DXVECTOR2 *)&GetGeoCenter(), D3DXVECTOR2(0, 0), 3000);
            JoinToGroup();

            if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_TRACK || m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_WHEEL)
                m_ChassisData.u1.s3.m_LastSolePos = GetGeoCenter();

            // int x0 = TruncFloat(m_PosX * INVERT(GLOBAL_SCALE_MOVE));
            // int y0 = TruncFloat(m_PosY * INVERT(GLOBAL_SCALE_MOVE));

            // AsRobot()->MoveTo(x0, y0);
            AsRobot()->MapPosCalc();

            CSound::AddSound(S_ROBOT_UPAL, GetGeoCenter());
        }

        return;
    }

    DCP();

    if (m_CurrState == ROBOT_CARRYING) {
        DCP();

        RCData data;

        float mul = (float)(1.0 - pow(CARRYING_SPEED, double(ms)));
        if (m_CargoFlyer->GetCarryData()->m_RobotElevatorField &&
            m_CargoFlyer->GetCarryData()->m_RobotElevatorField->m_Activated) {
            // m_Matrix._43 -= (0.01f * ms);
            m_CargoFlyer->GetCarryData()->m_RobotMassFactor += (0.0005f * ms);
            if (m_CargoFlyer->GetCarryData()->m_RobotMassFactor > 1.0f) {
                m_CargoFlyer->GetCarryData()->m_RobotMassFactor = 1.0f;
            }

            // if (FRND(1) < mul * 0.5f)
            //    g_MatrixMap->AddEffect(CMatrixEffect::CreateShorted(g_MatrixHeap, m_CargoFlyer->GetPos(),
            //    *(D3DXVECTOR3 *)&m_Matrix._41, FRND(400) + 100));
        }
        else {
        }

        m_FallingSpeed -= float(ms) * 0.013f;
        if (m_FallingSpeed < 0)
            m_FallingSpeed = 0;

        DCP();

        D3DXVECTOR3 move, delta(m_CargoFlyer->GetPos() - D3DXVECTOR3(0, 0, CARRYING_DISTANCE) - m_Core->m_GeoCenter);
        // float x = D3DXVec3Length(&delta);
        move = delta * mul * m_CargoFlyer->GetCarryData()->m_RobotMassFactor;
        move.z -= m_FallingSpeed * float(ms) * 0.013f;
        *(D3DXVECTOR3 *)&m_Core->m_Matrix._41 += move;

        float cz = g_MatrixMap->GetZ(m_Core->m_Matrix._41, m_Core->m_Matrix._42);
        if (m_Core->m_Matrix._43 < cz)
            m_Core->m_Matrix._43 = cz;

        m_CargoFlyer->GetCarryData()->m_RobotUp.x +=
                move.x * 0.03f + m_CargoFlyer->GetCarryData()->m_RobotUpBack.x * mul;
        m_CargoFlyer->GetCarryData()->m_RobotUp.y +=
                move.y * 0.03f + m_CargoFlyer->GetCarryData()->m_RobotUpBack.y * mul;

        Vec2Truncate(*(D3DXVECTOR2 *)&m_CargoFlyer->GetCarryData()->m_RobotUp, 1);

        m_CargoFlyer->GetCarryData()->m_RobotUpBack.x -= m_CargoFlyer->GetCarryData()->m_RobotUp.x * 0.08f;
        m_CargoFlyer->GetCarryData()->m_RobotUpBack.y -= m_CargoFlyer->GetCarryData()->m_RobotUp.y * 0.08f;
        ;
        m_CargoFlyer->GetCarryData()->m_RobotUpBack.z = 0;

        float mul2 = (float)pow(0.999, double(ms));
        (*(D3DXVECTOR2 *)&m_CargoFlyer->GetCarryData()->m_RobotUp) *= mul2;

        Vec2Truncate(*(D3DXVECTOR2 *)&m_CargoFlyer->GetCarryData()->m_RobotUpBack, 0.4f);

        float da = mul * mul * (float)AngleDist(m_CargoFlyer->GetAngle(), m_CargoFlyer->GetCarryData()->m_RobotAngle);
        m_CargoFlyer->GetCarryData()->m_RobotAngle -= da;

        *((D3DXVECTOR2 *)&m_Forward) = RotatePoint(*(D3DXVECTOR2 *)&m_CargoFlyer->GetCarryData()->m_RobotForward,
                                                   m_CargoFlyer->GetCarryData()->m_RobotAngle);
        m_Forward.z = m_CargoFlyer->GetCarryData()->m_RobotForward.z;

        RChange(MR_Matrix);
        m_CalcBoundsLastTime = g_MatrixMap->GetTime() - 10000;

        D3DXVECTOR3 vmin, vmax;
        if (CalcBounds(vmin, vmax))
            ERROR_E;
        m_Core->m_GeoCenter = (vmin + vmax) * 0.5f;

        data.neardist2 = 1e30f;
        data.nearest = NULL;

        bool hit = g_MatrixMap->FindObjects(m_Core->m_GeoCenter, m_Core->m_Radius * 0.5f, 0.5f, TRACE_ALL, NULL,
                                            CollisionRobots, (uintptr_t)&data);

        if (hit) {
            float dist = (float)sqrt(data.neardist2);
            if (dist >= 0.000001f)
                data.norm *= INVERT(dist);
            else
                D3DXVec3Normalize(&data.norm, &data.norm);

            *(D3DXVECTOR3 *)&m_Core->m_Matrix._41 +=
                    data.norm * (data.nearest->GetRadius() * 0.5f + m_Core->m_Radius * 0.5f - dist);
        }

        //DWORD tc = g_MatrixMap->GetColor(m_Core->m_GeoCenter.x, m_Core->m_GeoCenter.y);
        // m_Core->m_TerainColor = LIC(tc,g_MatrixMap->m_Terrain2ObjectTargetColor,
        // g_MatrixMap->m_Terrain2ObjectInfluence);
        m_Core->m_TerainColor = 0xFFFFFFFF;

        // m_PosX = m_Matrix._41;
        // m_PosY = m_Matrix._42;
        m_PosX = m_Core->m_GeoCenter.x;
        m_PosY = m_Core->m_GeoCenter.y;

        RChange(MR_Matrix | MR_ShadowProjGeom | MR_ShadowProjTex | MR_ShadowStencil);

        // RNeed(MR_Matrix);
        if (m_CargoFlyer->GetCarryData()->m_RobotElevatorField == NULL) {
            m_CargoFlyer->GetCarryData()->m_RobotElevatorField =
                    (CMatrixEffectElevatorField *)CMatrixEffect::CreateElevatorField(
                            m_CargoFlyer->GetPos(), m_Core->m_GeoCenter, m_Core->m_Radius, m_Forward);
            if (!g_MatrixMap->AddEffect(m_CargoFlyer->GetCarryData()->m_RobotElevatorField))
                m_CargoFlyer->GetCarryData()->m_RobotElevatorField = NULL;
        }
        else {
            m_CargoFlyer->GetCarryData()->m_RobotElevatorField->UpdateData(
                    m_CargoFlyer->GetPos(), *(D3DXVECTOR3 *)&m_Core->m_Matrix._41, m_Core->m_Radius, m_Forward);
        }

        return;
    }
    if (IsShorted())
        return;

    DCP();

    // Normals. This makes robots slanted on slopes
    {
        float mul = (float)(1.0 - pow(0.996, double(ms)));
        D3DXVECTOR3 up;
        g_MatrixMap->GetNormal(&up, m_PosX, m_PosY, true);
        *(D3DXVECTOR3 *)&m_Core->m_Matrix._31 = LERPVECTOR(mul, *(D3DXVECTOR3 *)&m_Core->m_Matrix._31, up);
        // On level ground, residual tilt decays into subnormals that slow every
        // subsequent matrix operation. Settle before squaring can underflow.
        if (Mods::switches().local_navigation) {
            auto &matrix = m_Core->m_Matrix;
            if (up.x == 0.f && fabsf(matrix._31) < 1.e-18f) matrix._31 = 0.f;
            if (up.y == 0.f && fabsf(matrix._32) < 1.e-18f) matrix._32 = 0.f;
        }
    }
    DCP();

    // soles
    if (m_CurrState != ROBOT_IN_SPAWN) {
        DCP();

        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_TRACK) {
            auto tmp = m_ChassisData.u1.s3.m_LastSolePos - m_Core->m_GeoCenter;
            float dist_sq = D3DXVec3LengthSq(&tmp);
            if (dist_sq > 100) {
                m_ChassisData.u1.s3.m_LastSolePos = m_Core->m_GeoCenter;
                int x = TruncFloat(m_Core->m_GeoCenter.x * INVERT(GLOBAL_SCALE));
                int y = TruncFloat(m_Core->m_GeoCenter.y * INVERT(GLOBAL_SCALE));
                SMatrixMapUnit *mu = g_MatrixMap->UnitGetTest(x, y);
                if (mu && mu->IsLand() && !mu->IsBridge()) {
                    float ang = (float)atan2(-m_Forward.x, m_Forward.y);
                    CMatrixEffect::CreateLandscapeSpot(NULL, *(D3DXVECTOR2 *)&m_Core->m_Matrix._41, ang, 2,
                                                       SPOT_SOLE_TRACK);
                }
            }
        }
        DCP();

        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_WHEEL) {
            auto tmp = m_ChassisData.u1.s3.m_LastSolePos - m_Core->m_GeoCenter;
            float dist_sq = D3DXVec3LengthSq(&tmp);
            if (dist_sq > 100) {
                m_ChassisData.u1.s3.m_LastSolePos = m_Core->m_GeoCenter;
                int x = TruncFloat(m_Core->m_GeoCenter.x * INVERT(GLOBAL_SCALE));
                int y = TruncFloat(m_Core->m_GeoCenter.y * INVERT(GLOBAL_SCALE));
                SMatrixMapUnit *mu = g_MatrixMap->UnitGetTest(x, y);
                if (mu && mu->IsLand() && !mu->IsBridge()) {
                    float ang = (float)atan2(-m_Forward.x, m_Forward.y);
                    CMatrixEffect::CreateLandscapeSpot(NULL, *(D3DXVECTOR2 *)&m_Core->m_Matrix._41, ang, 3.0f,
                                                       SPOT_SOLE_WHEEL);
                }
            }
        }
    }
    DCP();

    if (m_CurrState == ROBOT_IN_SPAWN) {
        DCP();

        if (GetBase()) {
            if (GetBase()->m_State == BASE_OPENED) {
                m_CurrState = ROBOT_BASE_MOVEOUT;
            }
        }
    }
    else if (m_CurrState == ROBOT_BASE_MOVEOUT) {
        DCP();
        LowLevelMove(ms, m_Forward * 100, true, false);
        DCP();
        RChange(MR_Matrix | MR_ShadowProjGeom | MR_ShadowProjTex | MR_ShadowStencil);

        if (GetBase()) {
            CMatrixBuilding *base = GetBase();
            DCP();
            D3DXVECTOR2 dist = D3DXVECTOR2(m_PosX, m_PosY) - base->m_Pos;
            if (D3DXVec2LengthSq(&dist) >= BASE_DIST * BASE_DIST) {
                DCP();
                GetLost(m_Forward);
                D3DXVec2Normalize(&dist, &dist);
                m_CurrState = ROBOT_SUCCESSFULLY_BUILD;
                RESETFLAG(m_ObjectState, ROBOT_FLAG_DISABLE_MANUAL);

                DCP();

                if (m_OrdersInPool == 0)
                    LowLevelStop();
                g_MatrixMap->m_Minimap.AddEvent(m_Core->m_GeoCenter.x, m_Core->m_GeoCenter.y, 0xff00ff00, 0xff00ff00);

                base->ResetSpawningBot();
                base->Close();
                SetBase(NULL);
                DCP();

                if (m_HasRally) {
                    m_HasRally = false;
                    if (g_MatrixMap->IsHumanSide(m_Side)) {
                        CMatrixSideUnit *side = g_MatrixMap->GetSideById(m_Side);
                        SETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);
                        side->PGOrderMoveTo(side->RobotToLogicGroup(this),
                                            CPoint(Float2Int(m_RallyPoint.x / GLOBAL_SCALE_MOVE) - ROBOT_MOVECELLS_PER_SIZE / 2,
                                                   Float2Int(m_RallyPoint.y / GLOBAL_SCALE_MOVE) - ROBOT_MOVECELLS_PER_SIZE / 2));
                        RESETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);
                    }
                }
            }
        }
        else {
            DCP();
            MustDie();
            return;
        }
        DCP();

        goto do_animation;
    }
    DCP();

    ////////////////Real-deal logic starts here
    ///:)))/////////////////////////////////////////////////////////////////////////
    if (m_CurrState != ROBOT_SUCCESSFULLY_BUILD)
        RChange(MR_Matrix | MR_ShadowProjGeom | MR_ShadowProjTex | MR_ShadowStencil);
    if (m_CurrState != ROBOT_SUCCESSFULLY_BUILD && m_CurrState != ROBOT_BASE_CAPTURE) {
        goto do_animation;
    }
    DCP();

    //    GatherInfo(ms);
    //    m_Environment.LogicTakt();

    // if(this == (CMatrixRobotAI*)g_MatrixMap->GetPlayerSide()->GetArcadedObject())
    //    CDText::T("Velocity", m_Speed);
    DCP();

    const CMatrixSideUnit *driver = Driver();
    const bool parallel_repair = UsesParallelRepair();
    if (driver && m_CurrState == ROBOT_SUCCESSFULLY_BUILD) {
        if (driver->DriveKeys(Pilot()) & Commands::DRIVE_AIMING) {
            RotateHull(driver->DriveAim(Pilot()));
        }
    }
    DCP();

    // TODO : fire while capture here!

    if (!driver) {
        const bool fire_at_ground = Mods::switches().order_queue && m_OrdersInPool > 0 &&
                                    m_OrdersList[0].GetOrderType() == ROT_FIRE &&
                                    m_OrdersList[0].m_Param4 == ROBOT_FIRE_GROUND;
        if (fire_at_ground) {
            const auto &order = m_OrdersList[0];
            const D3DXVECTOR3 point(order.m_Param1, order.m_Param2, order.m_Param3);
            RotateRobot(point);
            RotateHull(point);
        }
        else if (m_Environment.m_Target && m_Environment.m_Target->IsRobot() &&
            m_Environment.m_Target->AsRobot()->m_CurrState == ROBOT_SUCCESSFULLY_BUILD) {
            DCP();
            bool capturing = FindOrderLikeThat(ROT_CAPTURE_FACTORY);

            CMatrixRobotAI *Enemy = (CMatrixRobotAI *)m_Environment.m_Target;
            D3DXVECTOR2 napr(0, 0);
            D3DXVECTOR3 enemy_pos(0, 0, 0);
            enemy_pos = D3DXVECTOR3(Enemy->m_PosX, Enemy->m_PosY, 0);
            napr = D3DXVECTOR2(Enemy->m_PosX, Enemy->m_PosY) - D3DXVECTOR2(m_PosX, m_PosY);
            D3DXVECTOR2 naprN;
            D3DXVec2Normalize(&naprN, &napr);

            float Cos = m_Forward.x * naprN.x + m_Forward.y * naprN.y;
            float needAngle = float(acos(Cos));
            //        RotateHull(D3DXVECTOR3(Enemy->m_PosX, Enemy->m_PosY, 0));
            if (fabs(needAngle) < MAX_HULL_ANGLE) {
                RotateHull(D3DXVECTOR3(Enemy->m_PosX, Enemy->m_PosY, 0));
            }
            else if (m_CollAvoid.x == 0 && m_CollAvoid.y == 0 && !capturing) {
                RotateRobot(D3DXVECTOR3(Enemy->m_PosX, Enemy->m_PosY, 0));
                RotateHull(D3DXVECTOR3(m_PosX + m_Forward.x, m_PosY + m_Forward.y, 0));
            }

            /*			Cos = m_Forward.x*m_HullForward.x + m_Forward.y*m_HullForward.y;
                        float realAngle = float(acos(Cos));

                        if(fabs(needAngle - realAngle) <= HULL_TO_ENEMY_ANGLE){
                            if(!Enemy->m_Environment.SearchEnemy(this)){
                                Enemy->m_Environment.AddToList(this);
                            }
                            m_FireTarget = Enemy;
                            Fire(Enemy->m_Core->m_GeoCenter + Enemy->m_Velocity);
                        }else{
                            StopFire();
                        }*/
        }
        else if (m_Environment.m_Target && m_Environment.m_Target->IsLiveActiveCannon()) {
            DCP();
            bool capturing = FindOrderLikeThat(ROT_CAPTURE_FACTORY);

            CMatrixCannon *Enemy = (CMatrixCannon *)m_Environment.m_Target;
            D3DXVECTOR2 napr(0, 0);
            D3DXVECTOR3 enemy_pos(0, 0, 0);
            enemy_pos = D3DXVECTOR3(Enemy->GetGeoCenter().x, Enemy->GetGeoCenter().y, 0);
            napr = D3DXVECTOR2(enemy_pos.x, enemy_pos.y) - D3DXVECTOR2(m_PosX, m_PosY);
            D3DXVECTOR2 naprN;
            D3DXVec2Normalize(&naprN, &napr);

            float Cos = m_Forward.x * naprN.x + m_Forward.y * naprN.y;
            float needAngle = float(acos(Cos));
            //        RotateHull(D3DXVECTOR3(Enemy->m_PosX, Enemy->m_PosY, 0));
            if (fabs(needAngle) < MAX_HULL_ANGLE) {
                RotateHull(enemy_pos);
            }
            else if (m_CollAvoid.x == 0 && m_CollAvoid.y == 0 && !capturing) {
                RotateRobot(enemy_pos);
                RotateHull(D3DXVECTOR3(m_PosX + m_Forward.x, m_PosY + m_Forward.y, 0));
            }

            /*			Cos = m_Forward.x*m_HullForward.x + m_Forward.y*m_HullForward.y;
                        float realAngle = float(acos(Cos));

                        if(fabs(needAngle - realAngle) <= HULL_TO_ENEMY_ANGLE){
                            m_FireTarget = Enemy;
                            Fire(Enemy->GetGeoCenter());
                        }else{
                            StopFire();
                        }*/
        }
        else if (m_Environment.m_Target && !FindOrderLikeThat(ROT_CAPTURE_FACTORY) &&
                 (m_Environment.m_Target->IsLiveBuilding() ||
                  (Mods::switches().objective_attack &&
                   m_Environment.m_Target->GetObjectType() == OBJECT_TYPE_MAPOBJECT &&
                   static_cast<CMatrixMapObject *>(m_Environment.m_Target)->IsAttackObjective()))) {
            DCP();

            //            CMatrixBuilding * Enemy = (CMatrixCannon*)m_Environment.m_Target;
            D3DXVECTOR2 napr(0, 0);
            D3DXVECTOR3 enemy_pos = m_WeaponDir;
            //            enemy_pos = D3DXVECTOR3(Enemy->GetGeoCenter().x, Enemy->GetGeoCenter().y, 0);
            napr = D3DXVECTOR2(enemy_pos.x, enemy_pos.y) - D3DXVECTOR2(m_PosX, m_PosY);
            D3DXVECTOR2 naprN;
            D3DXVec2Normalize(&naprN, &napr);

            float Cos = m_Forward.x * naprN.x + m_Forward.y * naprN.y;
            float needAngle = float(acos(Cos));
            if (fabs(needAngle) < MAX_HULL_ANGLE) {
                RotateHull(enemy_pos);
            }
            else if (m_CollAvoid.x == 0 && m_CollAvoid.y == 0) {
                RotateRobot(enemy_pos);
                RotateHull(D3DXVECTOR3(m_PosX + m_Forward.x, m_PosY + m_Forward.y, 0));
            }
        }
        else {
            if (!driver) {
                StopFire();
                if (Mods::switches().formations && !m_Environment.m_Target && m_CurrState == ROBOT_SUCCESSFULLY_BUILD &&
                    g_MatrixMap->IsHumanControlled(m_Side)) {
                    if (auto *side = g_MatrixMap->GetSideById(m_Side))
                        side->FormationState().FaceFront(*side, *this);
                }
                RotateHull(D3DXVECTOR3(m_PosX + m_Forward.x, m_PosY + m_Forward.y, 0));
            }
        }
    }

    DCP();

    // ORDERS PROCESSING/////////////////////////////////////////////////////

    // The person driving this robot: the keys they hold (drive commands bring them to every peer).
    if (driver) {
        const int keys = driver->DriveKeys(Pilot());
        // ManualExtras (the manual control+ mod): sideways, and the turning of a chassis that turns to go sideways.
        const auto &hooks = ModHooks::hooks();
        const bool extras = Mods::switches().manual_extras && hooks.drive_strafe && hooks.drive_turn;
        const int strafe = extras ? hooks.drive_strafe(keys) : 0;  // 1 right, -1 left
        if (!extras)
            m_DriveSplit = false;
        if (Shooter::on()) {
            // Shooter (the shooter mod): the chassis turns by the aim and the moves, not by the turn keys.
            hooks.shooter_turn(*this, keys, driver->DriveAim(Pilot()));
        }
        else if (extras && hooks.drive_turn(*this, keys, strafe)) {
        }
        else {
            if (keys & Commands::DRIVE_LEFT)
            {
                RotateRobotLeft();
            }
            if (keys & Commands::DRIVE_RIGHT)
            {
                RotateRobotRight();
            }
        }
        if (keys & Commands::DRIVE_FIRE)
        {
            if (!FindOrderLikeThat(ROT_FIRE)) {
                Fire(driver->DriveAim(Pilot()));
            }
        }
        else {
            if (FindOrderLikeThat(ROT_FIRE)) {
                StopFire();
            }
        }
        // Going forward or back: the move order below then follows the held key (the interface gave it
        // on a key press before).
        // ManualExtras: sideways alone goes as forward does (the move order below then follows the keys).
        const bool sideways = strafe && !(keys & Commands::DRIVE_BACKWARD);
        if (((keys & Commands::DRIVE_FORWARD) || sideways) && !FindOrderLikeThat(ROT_MOVE_TO)) {
            D3DXVECTOR3 vel = m_Forward * GetMaxSpeed();
            MoveTo(Float2Int((m_PosX + vel.x) / GLOBAL_SCALE_MOVE), Float2Int((m_PosY + vel.y) / GLOBAL_SCALE_MOVE));
        }
        else if ((keys & (Commands::DRIVE_FORWARD | Commands::DRIVE_BACKWARD)) == Commands::DRIVE_BACKWARD &&
                 !FindOrderLikeThat(ROT_MOVE_TO_BACK)) {
            D3DXVECTOR3 vel = m_Forward * GetMaxSpeed();
            MoveToBack(Float2Int((m_PosX - vel.x) / GLOBAL_SCALE_MOVE), Float2Int((m_PosY - vel.y) / GLOBAL_SCALE_MOVE));
        }
    }
    DCP();

    if (FLAG(m_ObjectState, ROBOT_FLAG_ROT_LEFT | ROBOT_FLAG_ROT_RIGHT)) {
        D3DXVECTOR3 dest;
        D3DXMATRIX rot_mat;

        float ang = 0;

        if (FLAG(m_ObjectState, ROBOT_FLAG_ROT_LEFT)) {
            ang -= GRAD2RAD(90.0f);
        } else {
            ang += GRAD2RAD(90.0f);
        }

        dest = m_Forward * m_maxSpeed;
        D3DXMatrixRotationZ(&rot_mat, ang);
        D3DXVec3TransformCoord(&dest, &dest, &rot_mat);
        dest.x += m_PosX;
        dest.y += m_PosY;

        RotateRobot(dest);
        RESETFLAG(m_ObjectState, ROBOT_FLAG_ROT_LEFT | ROBOT_FLAG_ROT_RIGHT);
    }
    DCP();

    if (!g_MatrixMap->IsHumanControlled(m_Side))
        TaktCaptureCandidate(ms);

    // if(this == g_MatrixMap->GetPlayerSide()->GetArcadedObject()){
    //    ASSERT(1);
    //}
    int cnt = 0;
    while (cnt < m_OrdersInPool) {
        float f1 = 0, f2 = 0, f3 = 0, x = 0, y = 0;
        D3DXVECTOR3 vvv;
        CMatrixBuilding *factory = NULL;
        int mx = 0, my = 0, d = 0;
        bool StillMoving = false;
        switch (m_OrdersList[0].GetOrderType()) {
            case ROT_MOVE_TO:
            case ROT_MOVE_TO_BACK: {
                DCP();
                if (driver) {
                    const int keys = driver->DriveKeys(Pilot());
                    const auto &hooks = ModHooks::hooks();
                    const bool extras = Mods::switches().manual_extras && hooks.drive_strafe && hooks.drive_sideways;
                    const int strafe = extras ? hooks.drive_strafe(keys) : 0;  // 1 right, -1 left
                    if (extras && (m_DriveSplit || strafe)) {
                        // ManualExtras (the manual control+ mod): sideways.
                        hooks.drive_sideways(*this, ms, keys, strafe);
                    }
                    else if (keys & Commands::DRIVE_FORWARD)
                    {
                        D3DXVECTOR3 dest(m_PosX, m_PosY, 0);
                        dest += m_Forward * m_maxSpeed;
                        LowLevelMove(ms, dest, true, true, false);
                    }
                    else if (driver->DriveKeys(Pilot()) & Commands::DRIVE_BACKWARD)
                    {
                        D3DXVECTOR3 dest(m_PosX, m_PosY, 0);
                        dest -= m_Forward * m_maxSpeed;
                        LowLevelMove(ms, dest, true, true, false, true);
                    }
                    else {
                        StopMoving();
                    }
                    MapPosCalc();
                    break;
                }

                // A capture driving onto a base's lift holds the moves over it (giving way to another robot). With the
                // CaptureStay switch (Planetary Battles Online mod) also as it sets up and captures there: the original
                // drove off the lift then, and the lift went down without the robot (which killed it).
                const auto stay = ModHooks::hooks().capture_stay;
                const bool staying = Mods::switches().capture_stay && stay;
                int i;
                for (i = 0; i < m_OrdersInPool; i++) {
                    if (m_OrdersList[i].GetOrderType() == ROT_CAPTURE_FACTORY &&
                        (staying ? stay(m_OrdersList[i].GetOrderPhase())
                                 : m_OrdersList[i].GetOrderPhase() == ROP_CAPTURE_IN_POSITION)) {
                        CMatrixBuilding *factory = (CMatrixBuilding *)m_OrdersList[i].GetStatic();
                        if (factory && factory->IsBase())
                            break;
                    }
                }
                if (i < m_OrdersInPool)
                    break;

                // int x0 = TruncFloat(robot_pos.x * INVERT(GLOBAL_SCALE_MOVE)) - COLLIDE_FIELD_R;
                // int y0 = TruncFloat(robot_pos.y * INVERT(GLOBAL_SCALE_MOVE)) - COLLIDE_FIELD_R;

                // g_MatrixMap->PlaceGet(m_Unit[0].u1.s1.m_Kind-1,m_PosX-20.0f,m_PosY-20.0f,&m_MapX,&m_MapY);
                MapPosCalc();

                CHECK_ROBOT_POS();
                //	            if(!(g_MatrixMap->PlaceFindNear(m_Unit[0].u1.s1.m_Kind-1,4,m_MapX,m_MapY,this))) ERROR_E;

                ZoneCurFind();
                // Some map spawns have no zone. Seed the route once and let the local
                // pathfinder check actual chassis clearance from the unchanged position.
                if (Mods::switches().path_recovery && m_ZoneCur < 0 && !m_MovePathCnt &&
                    g_MatrixMap->m_RN.m_ZoneCnt > 0 && g_MatrixMap->MoveGetTest(m_MapX, m_MapY))
                    m_ZoneCur = g_MatrixMap->ZoneFindNear(m_Unit[0].u1.s1.m_Kind - 1, m_MapX, m_MapY);

                if (m_ZoneCur < 0) {
                    if (m_MovePathCnt > 0)
                        MoveByMovePath(ms);

                    break;
                }

                /*                if(m_ZonePathNext>=0 && m_ZonePathNext<m_ZonePathCnt) {
                                    if(m_ZoneCur==m_ZonePath[m_ZonePathNext]) {
                                        m_ZonePathNext++;
                                        m_MovePathCur=0;
                                        m_MovePathCnt=0;
                                    }
                                }*/
                if (m_ZonePathNext >= 0 && m_ZonePathNext < m_ZonePathCnt) {
                    if (m_MovePathDistFollow > m_MovePathDist * 0.7) {
                        int i;
                        for (i = m_ZonePathNext; i < m_ZonePathCnt; i++) {
                            if (m_ZonePath[i] == m_ZoneCur) {
                                m_ZonePathNext = i + 1;
                                m_MovePathCur = 0;
                                m_MovePathCnt = 0;
                                break;
                            }
                        }
                        if (i >= m_ZonePathCnt) {
                            m_ZonePathCnt = 0;
                            m_MovePathCur = 0;
                            m_MovePathCnt = 0;
                        }
                    }
                }

                if (m_MovePathCnt > 0) {
                    MoveByMovePath(ms);
                    break;
                }
                if (m_ZoneDes < 0) {
                    m_ZoneDes = g_MatrixMap->ZoneFindNear(m_Unit[0].u1.s1.m_Kind - 1, m_DesX, m_DesY);
                    m_ZonePathCnt = 0;
                }

                if (m_ZonePathCnt <= 0) {
                    ZonePathCalc();
                }

                ZoneMoveCalc();
                if (m_MovePathCnt <= 0)
                    StopMoving();
                else if (Mods::switches().path_recovery && m_MovePathCnt >= 2 &&
                         !g_MatrixMap->IsHumanControlled(GetSide()) && m_OrdersList[0].GetOrderPhase() == ROP_EMPTY_PHASE)
                    // AI can alternate between two valid goals each tick. Don't let
                    // planning consume the entire tick while the old velocity persists.
                    MoveByMovePath(ms);

                break;
            }
            case ROT_MOVE_RETURN: {
                DCP();
                if (!FindOrderLikeThat(ROT_MOVE_TO)) {
                    int yielded_to = 0;
                    m_OrdersList[0].GetParams(&f1, &f2, &f3, &yielded_to);
                    const bool waiting_for_robot = yielded_to > 0 &&
                        (Mods::switches().friendly_yield || Mods::switches().formations);
                    // An interrupted move may target a distant occupied cell.
                    // Retry the normal route instead of waiting here for that
                    // cell to clear. Keep short parking returns precise.
                    const bool resume_route = waiting_for_robot && Mods::switches().local_navigation &&
                        std::abs(f3) != 2.f && g_MatrixMap->GetTime() - m_MoveTestChange >= 900 &&
                        POW2(m_PosX - (f1 + 2) * GLOBAL_SCALE_MOVE) +
                        POW2(m_PosY - (f2 + 2) * GLOBAL_SCALE_MOVE) > POW2(COLLIDE_BOT_R * 4);
                    if (waiting_for_robot && !resume_route) {
                        // A short sidestep can leave us within one cell of our assigned
                        // group slot. Avoid waiting for a pass just to drive back into it.
                        if (Mods::switches().local_navigation && std::abs(f3) == 2.f &&
                            g_MatrixMap->GetTime() - m_MoveTestChange >= 1800 &&
                            !IsDriven() && !GetCaptureFactory() && GetEnv()->m_Place < 0 &&
                            GetEnv()->m_PlaceAdd == CPoint(Float2Int(f1), Float2Int(f2)) &&
                            POW2(m_PosX - (f1 + 2) * GLOBAL_SCALE_MOVE) +
                            POW2(m_PosY - (f2 + 2) * GLOBAL_SCALE_MOVE) <= POW2(GLOBAL_SCALE_MOVE)) {
                            GetEnv()->m_PlaceAdd = CPoint(GetMapPosX(), GetMapPosY());
                            RemoveOrderFromTop();
                            continue;
                        }
                        auto *other = Commands::find(yielded_to);
                        if (other && other->IsLiveRobot() && other->GetSide() == m_Side &&
                            other->AsRobot()->FindOrderLikeThat(ROT_MOVE_TO)) {
                            auto *requester = other->AsRobot();
                            const D3DXVECTOR2 delta(m_PosX - requester->m_PosX, m_PosY - requester->m_PosY);
                            const D3DXVECTOR2 dir(requester->m_Forward.x, requester->m_Forward.y);
                            const float ahead = D3DXVec2Dot(&delta, &dir);
                            const float beside = std::abs(delta.x * dir.y - delta.y * dir.x);
                            // A stalled squadmate cannot complete a pass. Let the yielding robot rejoin.
                            const bool passing = Mods::switches().formations && GetGroupLogic() >= 0 &&
                                requester->GetGroupLogic() == GetGroupLogic();
                            // A new order can divert the requester before it passes us.
                            // Resume only when a clear strip separates both routes.
                            const auto diverted = [&] {
                                if (!Mods::switches().local_navigation ||
                                    g_MatrixMap->GetTime() - m_MoveTestChange < 1800 ||
                                    (g_MatrixMap->GetTime() / LOGIC_TAKT_PERIOD + GetSimId()) % 10 != 0)
                                    return false;
                                CPoint goal;
                                if (!requester->GetMoveToCoords(goal)) return false;
                                constexpr float offset = ROBOT_MOVECELLS_PER_SIZE * .5f;
                                const auto separated = [&](float gap, float end, float pos, int dest, bool x) {
                                    const float sign = gap < 0 ? -1.f : 1.f;
                                    const float limit = std::min(sign * pos, sign * (end + offset) * GLOBAL_SCALE_MOVE)
                                        - COLLIDE_BOT_R * 2.3f;
                                    if (sign * (pos - gap) >= limit ||
                                        sign * (dest + offset) * GLOBAL_SCALE_MOVE >= limit) return false;
                                    for (int i = requester->m_MovePathCur + 1; i < requester->m_MovePathCnt; ++i) {
                                        const auto &p = requester->m_MovePath[i];
                                        if (sign * ((x ? p.x : p.y) + offset) * GLOBAL_SCALE_MOVE >= limit)
                                            return false;
                                    }
                                    return true;
                                };
                                return separated(delta.x, f1, m_PosX, goal.x, true) ||
                                       separated(delta.y, f2, m_PosY, goal.y, false);
                            };
                            if ((!passing || requester->m_Speed > ZERO_VELOCITY) &&
                                ahead > -COLLIDE_BOT_R * 2.2f && ahead < COLLIDE_BOT_R * 6 &&
                                beside < COLLIDE_BOT_R * 6 && !diverted()) {
                                // A robot waiting to rejoin can itself still block the lane.
                                // Stagger retries and only look for another pocket at contact.
                                const bool still_blocking = Mods::switches().local_navigation &&
                                    D3DXVec2LengthSq(&delta) < POW2(COLLIDE_BOT_R * 2.1f) &&
                                    g_MatrixMap->GetTime() - requester->m_MoveTestChange >= 500 &&
                                    (g_MatrixMap->GetTime() / LOGIC_TAKT_PERIOD + GetSimId()) % 25 == 0;
                                if (still_blocking || (f3 < 0 && D3DXVec2LengthSq(&delta) < POW2(COLLIDE_BOT_R * 2.8f))) {
                                    if (const auto next = FindYieldPlace(*this, *requester, dir, f3 < 0, still_blocking)) {
                                        m_OrdersList[0].m_Param3 = next->retreat ? -std::abs(f3) : std::abs(f3);
                                        MoveTo(next->cell.x, next->cell.y);
                                        m_OrdersList[0].m_Param4 = move_after_yield;
                                    }
                                }
                                break;
                            }
                        }
                    }
                    if (resume_route || g_MatrixMap->PlaceIsEmpty(m_Unit[0].u1.s1.m_Kind - 1, 4, Float2Int(f1), Float2Int(f2), this)) {
                        RemoveOrderFromTop();
                        MoveTo(Float2Int(f1), Float2Int(f2));
                        if (waiting_for_robot && !resume_route)
                            m_OrdersList[0].m_Param4 = move_after_yield;
                        continue;
                    }
                    // Idle parking is optional. Release its reservation when a different
                    // unit has taken the spot. Never drop an interrupted destination.
                    if (waiting_for_robot && Mods::switches().local_navigation && std::abs(f3) == 2.f &&
                        g_MatrixMap->GetTime() - m_MoveTestChange >= 900) {
                        RemoveOrderFromTop();
                        continue;
                    }
                }
                break;
            }
            case ROT_STOP_MOVE: {
                DCP();
                if (0 /*this == (CMatrixRobotAI*)g_MatrixMap->GetPlayerSide()->GetArcadedObject()*/) {
                    LowLevelDecelerate(ms, true, true);
                    if (m_Speed <= ZERO_VELOCITY) {
                        LowLevelStop();
                        RemoveOrderFromTop();
                    }
                }
                else {
                    LowLevelStop();
                    RemoveOrderFromTop();
                }
                SETFLAG(m_ObjectState, ROBOT_FLAG_COLLISION);
                RChange(MR_Matrix | MR_ShadowProjTex | MR_ShadowStencil);
                continue;
            }
            case ROT_FIRE: {
                DCP();

                int type;

                m_OrdersList[0].GetParams(&f1, &f2, &f3, &type);
                const bool offensive = type == 0 || (type == ROBOT_FIRE_GROUND && Mods::switches().order_queue);

                if (driver) {
                    // Shooter: along the hull (it turns to the aim at its own speed: the ring shows where it is).
                    m_WeaponDir = Shooter::on() ? Shooter::hull_aim(*this, driver->DriveAim(Pilot())) : driver->DriveAim(Pilot());
                }
                else {
                    /*
                                        D3DXVECTOR2 napr = D3DXVECTOR2(f1, f2) - D3DXVECTOR2(m_PosX, m_PosY);
                                        D3DXVECTOR2 naprN;
                                        D3DXVec2Normalize(&naprN, &napr);

                                        float Cos = m_Forward.x*naprN.x + m_Forward.y*naprN.y;
                                        float needAngle = float(acos(Cos));

                                        if(fabs(needAngle) <= MAX_HULL_ANGLE)
                                            RotateHull(D3DXVECTOR3(f1, f2, 0));
                                        else
                                            RotateRobot(D3DXVECTOR3(f1, f2, 0));
                    */
                    m_WeaponDir.x = f1;
                    m_WeaponDir.y = f2;
                    m_WeaponDir.z = f3;
                }
                for (int nC = 0; nC < m_WeaponsCnt; ++nC) {
                    if (m_Weapons[nC].IsEffectPresent()) {
                        // ManualExtras: a slot its driver turned off holds its fire.
                        const int slot = m_Weapons[nC].m_Unit ? m_Weapons[nC].m_Unit->u1.s1.m_Slot : 0;
                        const auto held = ModHooks::hooks().slot_off;
                        if (driver && Mods::switches().manual_extras && held && held(driver->DriveKeys(Pilot()), slot)) {
                            m_Weapons[nC].FireEnd();
                        }
                        else if (m_Weapons[nC].GetWeaponType() == WEAPON_REPAIR) {
                            if (parallel_repair)
                                continue;
                            if (type == 2)
                                m_Weapons[nC].FireBegin(m_Velocity * (1.0f / LOGIC_TAKT_PERIOD), this);
                            else
                                m_Weapons[nC].FireEnd();
                        }
                        else if (m_Weapons[nC].GetWeaponType() == WEAPON_BOMB) {
                            if (offensive || (type == ROBOT_FIRE_MORTAR_ONLY && Mods::switches().indirect_mortar))
                                m_Weapons[nC].FireBegin(D3DXVECTOR3(f1, f2, f3), this);
                            else
                                m_Weapons[nC].FireEnd();
                        }
                        else {
                            if (offensive)
                                m_Weapons[nC].FireBegin(m_Velocity * (1.0f / LOGIC_TAKT_PERIOD), this);
                            else
                                m_Weapons[nC].FireEnd();
                        }
                    }
                }
                break;
            }
            case ROT_STOP_FIRE: {
                LowLevelStopFire(parallel_repair);
                RemoveOrderFromTop();
                continue;
            }
            case ROT_CAPTURE_FACTORY: {
                DCP();

                factory = (CMatrixBuilding *)m_OrdersList[0].GetStatic();
                if (factory == NULL)
                    break;
                factory->SetCapturedBy(this);

                D3DXVECTOR3 rotPos(0, 0, 0);
                const bool factory_ring_order = Mods::switches().factory_ring && !factory->IsBase();
                const bool at_center = fabs(m_PosX - factory->m_Pos.x) < capture_center_tolerance &&
                                       fabs(m_PosY - factory->m_Pos.y) < capture_center_tolerance;

                const auto phase = m_OrdersList[0].GetOrderPhase();
                if (Mods::switches().group_positions && factory->IsBase() &&
                    (phase == ROP_EMPTY_PHASE || phase == ROP_CAPTURE_MOVING)) {
                    // Enter as soon as the gate is reached, even if the free destination was farther away.
                    const auto &matrix = factory->GetMatrix();
                    const auto gate = factory->m_Pos + D3DXVECTOR2(matrix._21, matrix._22) * 100.f;
                    const auto offset = D3DXVECTOR2(m_PosX, m_PosY) - gate;
                    if (D3DXVec2LengthSq(&offset) <= POW2(30.f)) {
                        StopMoving();
                        m_OrdersList[0].SetPhase(ROP_CAPTURE_IN_POSITION);
                        break;
                    }
                }
                if (phase == ROP_EMPTY_PHASE) {
                    // kshhhhchk "Acknowledge" kshhhhchk
                    if (at_center) {
                        m_OrdersList[0].SetPhase(ROP_CAPTURE_SETTING_UP);
                        break;
                    }

                    if (factory_ring_order) {
                        const auto place = FindFactoryCapturePlace(*this, *factory);
                        if (!place)
                            break;
                        mx = place->x;
                        my = place->y;
                    }
                    else if (factory->IsBase()) {
                        D3DXVECTOR2 tgtpos(factory->m_Pos + (*(D3DXVECTOR2 *)&factory->GetMatrix()._21) * 100.0f);

                        mx = TruncFloat(tgtpos.x / GLOBAL_SCALE_MOVE - (ROBOT_MOVECELLS_PER_SIZE / 2));
                        my = TruncFloat(tgtpos.y / GLOBAL_SCALE_MOVE - (ROBOT_MOVECELLS_PER_SIZE / 2));

                        g_MatrixMap->PlaceFindNear(m_Unit[0].u1.s1.m_Kind - 1, 4, mx, my, this);
                    }
                    else {
                        mx = TruncFloat(factory->m_Pos.x / GLOBAL_SCALE_MOVE - (ROBOT_MOVECELLS_PER_SIZE / 2));
                        my = TruncFloat(factory->m_Pos.y / GLOBAL_SCALE_MOVE - (ROBOT_MOVECELLS_PER_SIZE / 2));
                        g_MatrixMap->PlaceFindNear(m_Unit[0].u1.s1.m_Kind - 1, 4, mx, my, this);
                    }
                    m_OrdersList[0].SetPhase(ROP_CAPTURE_MOVING);
                    MoveTo(mx, my);
                    rotPos = D3DXVECTOR3(mx * GLOBAL_SCALE_MOVE, my * GLOBAL_SCALE_MOVE, 0);
                    m_OrdersList[0].SetPhase(ROP_CAPTURE_MOVING);
                    cnt--;
                }
                else if (m_OrdersList[0].GetOrderPhase() == ROP_CAPTURE_MOVING) {
                    // kshhhhchk "moving on" kshhhhchk
                    D3DXVECTOR2 tmp = factory->m_Pos - D3DXVECTOR2(m_PosX, m_PosY);
                    D3DXVECTOR3 dist = D3DXVECTOR3(tmp.x, tmp.y, 0);
                    if (factory->IsBase()) {
                        if (!FindOrderLikeThat(ROT_MOVE_TO, ROP_CAPTURE_MOVING) &&
                            D3DXVec3LengthSq(&dist) <= (BASE_DIST + 60) * (BASE_DIST + 60)) {
                            m_OrdersList[0].SetPhase(ROP_CAPTURE_IN_POSITION);
                        }
                        else if (Mods::switches().group_positions && !FindOrderLikeThat(ROT_MOVE_TO) &&
                                 !FindOrderLikeThat(ROT_MOVE_RETURN)) {
                            // A sidestep or a crowded gate can end the approach outside lift range.
                            m_OrdersList[0].SetPhase(ROP_EMPTY_PHASE);
                        }
                    }
                    else if (factory_ring_order && !FindOrderLikeThat(ROT_MOVE_TO, ROP_CAPTURE_MOVING)) {
                        m_OrdersList[0].SetPhase(D3DXVec3LengthSq(&dist) < POW2(float(CAPTURE_RADIUS))
                                                       ? ROP_CAPTURE_IN_POSITION : ROP_EMPTY_PHASE);
                    }
                    else {
                        if (!FindOrderLikeThat(ROT_MOVE_TO, ROP_CAPTURE_MOVING) && D3DXVec3LengthSq(&dist) <=
                                                                                           (BASE_DIST) * (BASE_DIST) /*(fabs(TruncFloat(m_PosX) - factory->m_Pos.x) < 5 && fabs(TruncFloat(m_PosY) - factory->m_Pos.y) < 5)*/) {
                            m_OrdersList[0].SetPhase(ROP_CAPTURE_IN_POSITION);
                        }
                    }
                }
                else if (m_OrdersList[0].GetOrderPhase() == ROP_CAPTURE_IN_POSITION) {
                    // kshhhhchk "i'm in position" kshhhhchk

                    if (factory->IsBase()) {
                        // The lift belongs to the unit being produced until it clears the gate.
                        // Keep the capture phase and retry even if the departing unit dies.
                        if (Mods::switches().path_recovery && factory->IsSpawningBot()) {
                            LowLevelStop();
                            break;
                        }
                        SetBase(factory);
                        if (factory->m_State != BASE_OPENED && factory->m_State != BASE_OPENING) {
                            factory->Open();
                            break;
                        }
                        else if (factory->m_State != BASE_OPENED) {
                            break;
                        }

                        SETFLAG(m_ObjectState, ROBOT_FLAG_DISABLE_MANUAL);

                        LowLevelMove(ms, D3DXVECTOR3(factory->m_Pos.x, factory->m_Pos.y, 0), false, false);
                    }
                    else {
                        const auto center = D3DXVECTOR3(factory->m_Pos.x, factory->m_Pos.y, 0);
                        if (!factory_ring_order || at_center || !FactoryPadOccupied(*this, *factory))
                            LowLevelMove(ms, center, true, true);
                    }

                    if (fabs(m_PosX - factory->m_Pos.x) < 2.0f && fabs(m_PosY - factory->m_Pos.y) < 2.0f) {
                        m_OrdersList[0].SetPhase(ROP_CAPTURE_SETTING_UP);
                        break;
                    }
                }
                else if (m_OrdersList[0].GetOrderPhase() == ROP_CAPTURE_SETTING_UP) {
                    // kshhhhchk "setting up devices" kshhhhchk
                    // The lift began to close under the robot (the base's new robot left it or died on it): raise
                    // it again, as on the way in (CaptureLift switch; the original game left the robot standing in
                    // the air where the top had been).
                    if (const auto raise = ModHooks::hooks().capture_raise; Mods::switches().capture_lift && raise)
                        raise(*factory);
                    if (RotateRobot(
                                D3DXVECTOR3(m_PosX + factory->GetMatrix()._21, m_PosY + factory->GetMatrix()._22, 0))) {
                        m_OrdersList[0].SetPhase(ROP_CAPTURING);
                        LowLevelStop();
                    }
                    RotateHull(D3DXVECTOR3(m_PosX + m_Forward.x, m_PosY + m_Forward.y, 0));
                }
                else if (m_OrdersList[0].GetOrderPhase() == ROP_CAPTURING) {
                    CMatrixSideUnit *ps = g_MatrixMap->GetPlayerSide();
                    if (ps->m_CurrSel == BUILDING_SELECTED || ps->m_CurrSel == BASE_SELECTED) {
                        CMatrixBuilding *bld = ((CMatrixBuilding *)ps->m_ActiveObject);
                        if (bld == factory) {
                            ps->Select(NOTHING, NULL);
                            ps->PLDropAllActions();
                        }
                    }

                    // kshhhhchk "captureing factory" kshhhhchk
                    if (factory->IsBase()) {
                        if (Mods::switches().capture_lift && ModHooks::hooks().capture_wait &&
                            ModHooks::hooks().capture_wait(*this, *factory)) {
                            // (CaptureLift: not riding the lift yet.)
                        }
                        else if (factory->m_State != BASE_CLOSED && factory->m_State != BASE_CLOSING) {
                            m_CurrState = ROBOT_BASE_CAPTURE;
                            factory->Close();
                        }
                        else if (factory->m_State == BASE_CLOSED) {
                            if (m_Side == PLAYER_SIDE) {
                                CSound::Play(S_ENEMY_BASE_CAPTURED);
                            }
                            else {
                                if (factory->m_Side == PLAYER_SIDE)
                                    CSound::Play(S_PLAYER_BASE_CAPTURED);
                            }

                            factory->m_Side = m_Side;
                            factory->m_BS.ClearStack();
                            RemoveOrderFromTop();
                            g_MatrixMap->StaticDelete(this);
                            return;
                        }
                    }
                    else {
                        if (factory_ring_order && !at_center) {
                            m_OrdersList[0].SetPhase(ROP_CAPTURE_IN_POSITION);
                            break;
                        }
                        if (factory->Capture(this) == CAPTURE_DONE) {
                            RemoveOrderFromTop();
                            continue;
                        }
                    }
                }
            } break;

            case ROT_STOP_CAPTURE: {
                DCP();

                RemoveOrderFromTop();
                continue;
            }
        }
        // Process next order
        ProcessOrdersList();
        cnt++;
    }
    DCP();

    //{
    //    if(this == (CMatrixRobotAI*)g_MatrixMap->GetPlayerSide()->GetArcadedObject() && m_Speed == 0){
    //        CMatrixMapStatic* statics = CMatrixMapStatic::GetFirstLogic();
    //
    //        while(statics){
    //            if(statics->GetObjectType() == OBJECT_TYPE_BUILDING && ((CMatrixBuilding*)statics)->m_Side != m_Side){
    //                CMatrixBuilding* eve_factory = (CMatrixBuilding*)statics;
    //                if(!eve_factory->m_BusyFlag.IsBusy() || (eve_factory->m_BusyFlag.IsBusy() &&
    //                eve_factory->m_BusyFlag.GetBusyBy() != this)){
    //                   D3DXVECTOR3 res = m_Core->m_GeoCenter - D3DXVECTOR3(eve_factory->m_Pos.x, eve_factory->m_Pos.y,
    //                   0); if(D3DXVec3LengthSq(&res) < 800 && eve_factory->Capture(this) == CAPTURE_DONE)
    //                   {
    //                        eve_factory->m_BusyFlag.Reset();
    //                   }
    //                }
    //            }
    //            statics = statics->GetNextLogic();
    //        }
    //    }
    //}
    {
        for (int nC = 0; nC < m_WeaponsCnt; ++nC) {
            if (m_Weapons[nC].IsEffectPresent() &&
                (m_Weapons[nC].m_On || driver)) {
                //            m_WeaponDir.x = g_MatrixMap->m_TraceStopPos.x;
                //    		m_WeaponDir.y = g_MatrixMap->m_TraceStopPos.y;
                // m_WeaponDir.z = g_MatrixMap->m_TraceStopPos.z;

                int mod = 0;
                if (m_Weapons[nC].GetWeaponType() == WEAPON_HOMING_MISSILE) {
                    mod = 1;
                }
                else if (m_Weapons[nC].GetWeaponType() == WEAPON_BOMB) {
                    mod = 1;
                }
                else {
                    mod = 2;
                }

                if ((m_Weapons[nC].m_Heat + (m_Weapons[nC].m_HeatMod * mod) > WEAPON_MAX_HEAT)) {
                    m_Weapons[nC].FireEnd();
                    continue;
                }

                float fire_dist = m_Weapons[nC].GetWeaponDist();
                D3DXVECTOR3 vPos(0, 0, 0), vDir(0, 0, 0);
                auto aim = m_WeaponDir;

                D3DXMATRIX m = (*m_Weapons[nC].m_Unit->m_Graph->GetMatrixById(1)) * m_Weapons[nC].m_Unit->m_Matrix;
                D3DXVec3TransformCoord(&vPos, &vPos, &m);

                D3DXVECTOR3 vWeapPos = D3DXVECTOR3(m._21, m._22, m._23);
                CMatrixMapStatic *repair_target = nullptr;
                if (parallel_repair && m_Weapons[nC].GetWeaponType() == WEAPON_REPAIR) {
                    repair_target = ParallelRepairPatient(*this, vPos, fire_dist);
                    if (!repair_target) {
                        m_Weapons[nC].FireEnd();
                        m_Weapons[nC].Takt(float(ms));
                        continue;
                    }
                    aim = repair_target->GetGeoCenter();
                    m_Weapons[nC].FireBegin(m_Velocity * (1.0f / LOGIC_TAKT_PERIOD), this);
                }

                vDir = aim - vPos;

                D3DXVec3Normalize(&vDir, &vDir);

                // CHECKRIDE
                // Fire distance checkride
                if (!driver && !repair_target) {
                    auto tmp = GetGeoCenter() - m_WeaponDir;
                    if (D3DXVec3LengthSq(&tmp) > fire_dist * fire_dist) {
                        m_Weapons[nC].FireEnd();
                        continue;
                    }
                }
                DCP();

                // Special weapons handler
                if (m_Weapons[nC].GetWeaponType() == WEAPON_BOMB) {
                    m_Weapons[nC].Modify(vPos, vWeapPos, m_WeaponDir);
                    m_Weapons[nC].Takt(float(ms));

                    if (m_Weapons[nC].IsFireWas()) {
                        // FIREINDAHOLE:
                        m_Weapons[nC].m_Heat += m_Weapons[nC].m_HeatMod;
                        if (m_Weapons[nC].m_Heat > WEAPON_MAX_HEAT) {
                            m_Weapons[nC].m_Heat = WEAPON_MAX_HEAT;
                        }

                        if (m_Weapons[nC].m_Unit->m_Graph->SetAnimByNameNoBegin(ANIMATION_NAME_FIRELOOP)) {
                            // not looped
                            m_Weapons[nC].m_Unit->m_Graph->SetAnimByName(ANIMATION_NAME_FIRE, 0);
                        }
                    }

                    continue;
                }
                else if (m_Weapons[nC].GetWeaponType() == WEAPON_BIGBOOM) {
                    // m_Weapons[nC].m_Weapon->Modify(vPos, vDir, m_Velocity * (1.0f/LOGIC_TAKT_PERIOD));
                    // m_Weapons[nC].m_Weapon->Takt(float(ms));
                    continue;
                }
                else if (m_Weapons[nC].GetWeaponType() == WEAPON_HOMING_MISSILE) {
                    // Special homing_missile handler
                    m_Weapons[nC].Modify(vPos, vDir, m_Velocity * (1.0f / LOGIC_TAKT_PERIOD));
                    m_Weapons[nC].Takt(float(ms));
                    if (m_Weapons[nC].IsFireWas()) {
                        // FIREINDAHOLE:
                        m_Weapons[nC].m_Heat += m_Weapons[nC].m_HeatMod;
                        if (m_Weapons[nC].m_Heat > WEAPON_MAX_HEAT) {
                            m_Weapons[nC].m_Heat = WEAPON_MAX_HEAT;
                        }
                    }
                    continue;
                }

                m_Weapons[nC].Modify(vPos, vDir, m_Velocity * (1.0f / LOGIC_TAKT_PERIOD));
                // Common weapons handler
                // Angle checkride

                // g_MatrixMap->m_DI.T(L"d",std::wstring(fire_dist));
                // g_MatrixMap->m_DI.T(L"d1",std::wstring(D3DXVec3Length(&vDir)));
                // g_MatrixMap->m_DI.T(L"d2",std::wstring(D3DXVec3Length(&D3DXVECTOR3(vPosNorm.x, vPosNorm.y, vDir.z))));

                // CHelper::Create(1, 0)->Line(vPos, vPos + vDir * (float)fire_dist, 0xffff0000, 0xffff0000);
                // CHelper::Create(1, 0)->Line(vPos, vPos + D3DXVECTOR3(vPosNorm.x, vPosNorm.y, vDir.z) *
                // (float)fire_dist);

                D3DXVECTOR2 dir1, dir2;
                D3DXVec2Normalize(&dir1, (D3DXVECTOR2 *)&vWeapPos);
                D3DXVec2Normalize(&dir2, (D3DXVECTOR2 *)&vDir);

                // float cos = vPosNorm.x*vDir.x + vPosNorm.y*vDir.y + /*vPosNorm.z*/vDir.z*vDir.z;

                float angle = (float)acos(D3DXVec2Dot(&dir1, &dir2));
                //            CDText::T("angle", angle);
                //            CDText::T("cos", cos);
                if (angle > BARREL_TO_SHOT_ANGLE && m_Weapons[nC].GetWeaponType() != WEAPON_REPAIR) {
                    m_Weapons[nC].FireEnd();
                    continue;
                }

                m_Weapons[nC].Takt(float(ms), repair_target);
                if (m_Weapons[nC].IsFireWas()) {
                    // FIREINDAHOLE:
                    m_Weapons[nC].m_Heat += m_Weapons[nC].m_HeatMod;
                    if (m_Weapons[nC].m_Heat > WEAPON_MAX_HEAT) {
                        m_Weapons[nC].m_Heat = WEAPON_MAX_HEAT;
                    }

                    if (m_Weapons[nC].m_Unit->m_Graph->SetAnimByNameNoBegin(ANIMATION_NAME_FIRELOOP)) {
                        // not looped
                        m_Weapons[nC].m_Unit->m_Graph->SetAnimByName(ANIMATION_NAME_FIRE, 0);
                    }
                }
            }
        }
    }
    DCP();

    for (int cnt = 0; cnt < m_WeaponsCnt; ++cnt) {
        if (m_Weapons[cnt].IsEffectPresent() && m_Weapons[cnt].GetWeaponType() != WEAPON_BIGBOOM) {
            if (m_Weapons[cnt].m_Heat > 0)
                m_Weapons[cnt].m_CoolDownPeriod += ms;
            else
                m_Weapons[cnt].m_CoolDownPeriod = 0;

            m_Weapons[cnt].m_HeatPeriod = 0;
            int period = 0;
            switch (m_Weapons[cnt].GetWeaponType()) {
                case WEAPON_VOLCANO:
                    period = g_Config.m_Overheat[WCP_VOLCANO];
                    break;
                case WEAPON_GUN:
                    period = g_Config.m_Overheat[WCP_GUN];
                    break;
                case WEAPON_LASER:
                    period = g_Config.m_Overheat[WCP_LASER];
                    break;
                case WEAPON_PLASMA:
                    period = g_Config.m_Overheat[WCP_PLASMA];
                    break;
                case WEAPON_BOMB:
                    period = g_Config.m_Overheat[WCP_BOMB];
                    break;
                case WEAPON_FLAMETHROWER:
                    period = g_Config.m_Overheat[WCP_FLAMETHROWER];
                    break;
                case WEAPON_HOMING_MISSILE:
                    period = g_Config.m_Overheat[WCP_HOMING_MISSILE];
                    break;
                case WEAPON_LIGHTENING:
                    period = g_Config.m_Overheat[WCP_LIGHTENING];
                    break;
            }
            while (m_Weapons[cnt].m_Heat > 0 && m_Weapons[cnt].m_CoolDownPeriod >= period) {
                m_Weapons[cnt].m_Heat -= m_Weapons[cnt].m_CoolDownMod;
                if (m_Weapons[cnt].m_Heat < 0) {
                    m_Weapons[cnt].m_Heat = 0;
                }
                m_Weapons[cnt].m_CoolDownPeriod -= period;
            }
        }
    }

    DCP();

    goto do_animation;
}

void CMatrixRobotAI::ZoneCurFind() {
    SMatrixMapMove *smm = g_MatrixMap->MoveGet(m_MapX, m_MapY);
    if (smm && smm->m_Zone >= 0) {
        m_ZoneCur = smm->m_Zone;
        return;
    }

    /*	mu=g_MatrixMap->UnitGet(m_MapX+1,m_MapY+1);
        if(mu && mu->m_Zone[m_Unit[0].m_Kind-1]>=0) { m_ZoneCur=mu->m_Zone[m_Unit[0].m_Kind-1]; return;	}

        mu=g_MatrixMap->UnitGet(m_MapX+1,m_MapY);
        if(mu && mu->m_Zone[m_Unit[0].m_Kind-1]>=0) { m_ZoneCur=mu->m_Zone[m_Unit[0].m_Kind-1]; return;	}

        mu=g_MatrixMap->UnitGet(m_MapX,m_MapY+1);
        if(mu && mu->m_Zone[m_Unit[0].m_Kind-1]>=0) { m_ZoneCur=mu->m_Zone[m_Unit[0].m_Kind-1]; return;	}*/

    // ERROR_E;
    //		m_ZoneCur=g_MatrixMap->ZoneFindNear(m_Unit[0].m_Kind-1,m_MapX,m_MapY);

    /*	//m_MovePathCnt
        int m_MovePathCnt=g_MatrixMap->ZoneMoveFindNear(m_Unit[0].m_Kind-1,m_MapX,m_MapY,m_MovePath);
        if(newcnt<=0) {
            SMatrixMapUnit * mu=g_MatrixMap->UnitGet(m_MapX,m_MapY);
            if(mu && mu->m_Zone[m_Unit[0].m_Kind-1]>=0) m_ZoneCur=mu->m_Zone[m_Unit[0].m_Kind-1];
            else m_ZoneCur=-1;
        } else m_ZoneCur=-1;*/
}

void CMatrixRobotAI::ZonePathCalc() {
    if (m_ZoneCur < 0)
        return;
    ASSERT(m_ZoneCur >= 0);

    if (!m_ZonePath)
        m_ZonePath = (int *)HAlloc(g_MatrixMap->m_RN.m_ZoneCnt * sizeof(int), g_MatrixHeap);
    //	m_ZonePathCnt=g_MatrixMap->ZoneFindPath(m_Unit[0].u1.s1.m_Kind-1,m_ZoneCur,m_ZoneDes,m_ZonePath);

    CMatrixSideUnit *side = g_MatrixMap->GetSideById(GetSide());
    if (g_MatrixMap->IsHumanSide(GetSide()) && GetGroupLogic() >= 0 &&
        side->m_PlayerGroup[GetGroupLogic()].m_RoadPath->m_ListCnt > 0) {
        m_ZonePathCnt = g_MatrixMap->FindPathInZone(m_Unit[0].u1.s1.m_Kind - 1, m_ZoneCur, m_ZoneDes,
                                                    side->m_PlayerGroup[GetGroupLogic()].m_RoadPath, 0, m_ZonePath,
                                                    g_TestRobot == this);
    }
    else if (!g_MatrixMap->IsHumanSide(GetSide()) && GetTeam() >= 0 && side->m_Team[GetTeam()].m_RoadPath->m_ListCnt > 0) {
        m_ZonePathCnt =
                g_MatrixMap->FindPathInZone(m_Unit[0].u1.s1.m_Kind - 1, m_ZoneCur, m_ZoneDes,
                                            side->m_Team[GetTeam()].m_RoadPath, 0, m_ZonePath, g_TestRobot == this);
    }
    else {
        m_ZonePathCnt = g_MatrixMap->FindPathInZone(m_Unit[0].u1.s1.m_Kind - 1, m_ZoneCur, m_ZoneDes, NULL, 0, m_ZonePath,
                                                    g_TestRobot == this);
    }
    if (m_ZonePathCnt > 0) {
        ASSERT(m_ZonePathCnt >= 2);
        m_ZonePathNext = 1;
    }
    else
        m_ZonePathNext = -1;

    if (!g_MatrixMap->IsHumanSide(GetSide()) && m_ZoneCur != m_ZoneDes &&
        m_ZonePathCnt <= 0) {  // Если дойти не можем, то меняем команду
        SetTeam(g_MatrixMap->GetSideById(GetSide())->ClacSpawnTeam(GetRegion(), m_Unit[0].u1.s1.m_Kind - 1));
        SetGroupLogic(-1);
    }
}

void CMatrixRobotAI::ZoneMoveCalc(bool bypass) {
    if (m_ZoneCur < 0)
        return;
    ASSERT(m_ZoneCur >= 0);
    //	ASSERT(m_ZoneNear>=0);

    // Every other live robot and turret of the battle (four sides of 60 robots, and the turrets): the original's 200
    // overflowed in a large battle, unchecked in a release build.
    constexpr int other_max = 1024;
    int other_cnt = 0;
    int other_size[other_max];
    CPoint *other_path_list[other_max];
    int other_path_cnt[other_max];
    CPoint other_des[other_max];
    CPoint current[other_max];

    const bool local = Mods::switches().local_navigation;
    const bool direct = local && !bypass && !PreciseMove(m_OrdersList[0].m_Param4);
    if (!bypass) {
        m_MoveTestChange = g_MatrixMap->GetTime();
        if (local) m_MoveTestPos = {m_PosX, m_PosY};
    }

    CMatrixMapStatic *obj = CMatrixMapStatic::GetFirstLogic();
    while (obj && other_cnt < other_max) {
        if (obj->IsLiveRobot() && obj != this) {
            CMatrixRobotAI *r = (CMatrixRobotAI *)obj;
            CPoint tp;
            if (!bypass && r->GetMoveToCoords(tp)) {
                ASSERT(other_cnt < other_max);
                other_size[other_cnt] = 4;
                if (r->m_MovePathCur < r->m_MovePathCnt) {
                    if (local) {
                        // The previous waypoint can be many cells behind a moving unit.
                        current[other_cnt] = CPoint(r->m_MapX, r->m_MapY);
                        other_path_list[other_cnt] = &current[other_cnt];
                        other_path_cnt[other_cnt] = 1;
                    }
                    else {
                        other_path_list[other_cnt] = r->m_MovePath + r->m_MovePathCur;
                        other_path_cnt[other_cnt] = r->m_MovePathCnt - r->m_MovePathCur;
                    }
                }
                else {
                    other_path_list[other_cnt] = NULL;
                    other_path_cnt[other_cnt] = 0;
                }
                other_des[other_cnt] = CPoint(r->m_DesX, r->m_DesY);
                other_cnt++;
            }
            else {
                ASSERT(other_cnt < other_max);
                other_size[other_cnt] = 4;
                other_path_list[other_cnt] = NULL;
                other_path_cnt[other_cnt] = 0;
                other_des[other_cnt] = CPoint(r->m_MapX, r->m_MapY);
                other_cnt++;
            }
        }
        else if (obj->IsLiveCannon()) {
            ASSERT(other_cnt < other_max);
            other_size[other_cnt] = 4;
            other_path_list[other_cnt] = NULL;
            other_path_cnt[other_cnt] = 0;
            other_des[other_cnt] =
                    CPoint(Float2Int(obj->AsCannon()->m_Pos.x / GLOBAL_SCALE_MOVE) - ROBOT_MOVECELLS_PER_SIZE / 2,
                           Float2Int(obj->AsCannon()->m_Pos.y / GLOBAL_SCALE_MOVE) - ROBOT_MOVECELLS_PER_SIZE / 2);
            other_cnt++;
        }
        obj = obj->GetNextLogic();
    }

    if (m_ZonePathNext >= 0) {
        m_MovePathCnt =
                g_MatrixMap->FindLocalPath(m_Unit[0].u1.s1.m_Kind - 1, 4, m_MapX, m_MapY, m_ZonePath + m_ZonePathNext - 1,
                                           m_ZonePathCnt - (m_ZonePathNext - 1), m_DesX, m_DesY, m_MovePath, other_cnt,
                                           other_size, other_path_list, other_path_cnt, other_des, g_TestRobot == this, direct);
    }
    else {
        m_MovePathCnt = g_MatrixMap->FindLocalPath(m_Unit[0].u1.s1.m_Kind - 1, 4, m_MapX, m_MapY, &m_ZoneCur, 1, m_DesX,
                                                   m_DesY, m_MovePath, other_cnt, other_size, other_path_list,
                                                   other_path_cnt, other_des, g_TestRobot == this, direct);
    }

    // int zonesou1=m_ZoneCur;
    // int zonesou2=m_ZoneCur;
    // int zonesou3=m_ZoneCur;
    // if(m_ZonePathNext>=0 && m_ZonePathNext<m_ZonePathCnt) {
    //	zonesou1=zonesou2=zonesou3=m_ZonePath[m_ZonePathNext];
    //	if((m_ZonePathNext+1)<m_ZonePathCnt) zonesou2=zonesou3=m_ZonePath[m_ZonePathNext+1];
    //}
    //   if((m_ZonePathNext+2)>=m_ZonePathCnt) {
    //    m_MovePathCnt=g_MatrixMap->ZoneMoveFind(m_Unit[0].m_Kind-1,4,m_MapX,m_MapY,m_ZoneCur,zonesou1,-1,zonesou3,m_DesX,m_DesY,m_MovePath);
    //   } else if(/*m_MovePathCnt<3 &&*/ (m_ZonePathNext+2)<m_ZonePathCnt) {
    //	zonesou3=m_ZonePath[m_ZonePathNext+2];
    //	m_MovePathCnt=g_MatrixMap->ZoneMoveFind(m_Unit[0].m_Kind-1,4,m_MapX,m_MapY,m_ZoneCur,zonesou1,zonesou2,zonesou3,m_DesX,m_DesY,m_MovePath);
    //}

    if (PreciseMove(m_OrdersList[0].m_Param4) && m_MovePathCnt > 2) {
        // Keep the grid path's right-angle turns when re-entering the passage from a side pocket.
        // Smoothing the approach can put the robot's collision circle into the corner before it is aligned.
        int kept = 1;
        CPoint previous = m_MovePath[0];
        for (int i = 1; i + 1 < m_MovePathCnt; ++i) {
            const auto cell = m_MovePath[i];
            const auto next = m_MovePath[i + 1];
            if (cell.x - previous.x != next.x - cell.x || cell.y - previous.y != next.y - cell.y)
                m_MovePath[kept++] = cell;
            previous = cell;
        }
        m_MovePath[kept++] = m_MovePath[m_MovePathCnt - 1];
        m_MovePathCnt = kept;
    }
    else {
        m_MovePathCnt = g_MatrixMap->OptimizeMovePath(m_Unit[0].u1.s1.m_Kind - 1, 4, m_MovePathCnt, m_MovePath);
    }
    m_MovePathCur = 0;

    m_MovePathDist = 0.0f;
    m_MovePathDistFollow = 0.0f;
    for (int i = 1; i < m_MovePathCnt; i++) {
        m_MovePathDist += GLOBAL_SCALE_MOVE * sqrt(float(m_MovePath[i - 1].Dist2(m_MovePath[i])));
    }
}

/*void CMatrixRobotAI::ZoneMoveCalcTo()
{
    ASSERT(m_ZoneCur>=0);
    m_MovePathCnt=g_MatrixMap->ZoneMoveIn(m_Unit[0].m_Kind-1,4,m_MapX,m_MapY,m_DesX,m_DesY,m_MovePath);
    m_MovePathCnt=g_MatrixMap->OptimizeMovePath(m_Unit[0].m_Kind-1,m_MovePathCnt,m_MovePath);
    m_MovePathCur=0;
}*/

float CMatrixRobotAI::CalcPathLength() {
    float dist = 0.0f;
    for (int i = m_MovePathCur; i < m_MovePathCnt - 1; i++) {
        dist += (float)sqrt(float(POW2(GLOBAL_SCALE_MOVE * m_MovePath[i].x - GLOBAL_SCALE_MOVE * m_MovePath[i + 1].x) +
                                  POW2(GLOBAL_SCALE_MOVE * m_MovePath[i].y - GLOBAL_SCALE_MOVE * m_MovePath[i + 1].y)));
    }
    return dist;
}

void CMatrixRobotAI::MoveByMovePath(int ms) {
    ASSERT(m_MovePathCnt > 0);
    ASSERT(m_MovePathCur >= 0 || m_MovePathCur < m_MovePathCnt - 1);

    const int previous_waypoint = m_MovePathCur;
    float sou_x = GLOBAL_SCALE_MOVE * m_MovePath[m_MovePathCur].x + GLOBAL_SCALE_MOVE * 2.0f;  //+GLOBAL_SCALE;//+5.0f;
    float sou_y = GLOBAL_SCALE_MOVE * m_MovePath[m_MovePathCur].y + GLOBAL_SCALE_MOVE * 2.0f;  //+GLOBAL_SCALE;//+5.0f;
    float des_x =
            GLOBAL_SCALE_MOVE * m_MovePath[m_MovePathCur + 1].x + GLOBAL_SCALE_MOVE * 2.0f;  //+GLOBAL_SCALE;//+5.0f;
    float des_y =
            GLOBAL_SCALE_MOVE * m_MovePath[m_MovePathCur + 1].y + GLOBAL_SCALE_MOVE * 2.0f;  //+GLOBAL_SCALE;//+5.0f;

    // float v_x=des_x-sou_x;
    // float v_y=des_y-sou_y;

    bool globalend = (m_DesX == m_MovePath[m_MovePathCur + 1].x) && (m_DesY == m_MovePath[m_MovePathCur + 1].y);

    const bool precise_turn = PreciseMove(m_OrdersList[0].m_Param4);
    LowLevelMove(ms, D3DXVECTOR3(des_x, des_y, 0), true, true,
                 precise_turn || (globalend && (m_MovePathCur + 1) == (m_MovePathCnt - 1)));
    // Collision handling can replace an occupied AI destination during this step.
    if (Mods::switches().local_navigation && m_MovePathCnt == 0)
        return;

    D3DXVECTOR2 vMe = D3DXVECTOR2(m_PosX, m_PosY) - D3DXVECTOR2(sou_x, sou_y);
    D3DXVECTOR2 vPath = D3DXVECTOR2(des_x, des_y) - D3DXVECTOR2(sou_x, sou_y);

    D3DXVECTOR3 vMeProj = Vec3Projection(D3DXVECTOR3(vPath.x, vPath.y, 0), D3DXVECTOR3(vMe.x, vMe.y, 0));

    float lengthMeProjSq = D3DXVec3LengthSq(&vMeProj);
    float lengthPathSq = D3DXVec2LengthSq(&vPath);

    if ((!(globalend || precise_turn) && lengthMeProjSq >= lengthPathSq &&
         (!Mods::switches().local_navigation || D3DXVec2Dot(&vPath, &vMe) >= 0.f)) ||
        ((globalend || precise_turn) && (POW2(m_PosX - des_x) + POW2(m_PosY - des_y) < 0.2f))) {
        m_MovePathCur++;
        if (m_MovePathCur >= m_MovePathCnt - 1) {
            m_ZonePathNext++;
            if (m_ZonePathNext < m_ZonePathCnt) {
                m_MovePathCur = 0;
                m_MovePathCnt = 0;
            }
            else {
                m_PosX = des_x;
                m_PosY = des_y;
                StopMoving();
            }
        }
    }

    // Если долго стоим на месте, то перерассчитать маршрут
    const bool local = Mods::switches().local_navigation && !precise_turn && !IsDriven() &&
                       m_OrdersList[0].GetOrderType() == ROT_MOVE_TO;
    const float remaining = POW2(m_PosX - des_x) + POW2(m_PosY - des_y);
    const int stalled = g_MatrixMap->GetTime() - m_MoveTestChange;
    const bool advanced = local && (m_MovePathCnt < 2 || m_MovePathCur != previous_waypoint);
    if (advanced || ((POW2(m_MoveTestPos.x - m_PosX) + POW2(m_MoveTestPos.y - m_PosY)) > POW2(5.0f) &&
        (!local || remaining < POW2(m_MoveTestPos.x - des_x) + POW2(m_MoveTestPos.y - des_y)))) {
        m_MoveTestPos.x = m_PosX;
        m_MoveTestPos.y = m_PosY;
        m_MoveTestChange = g_MatrixMap->GetTime();
    }
    else if (precise_turn && stalled >= 900 && Mods::switches().local_navigation &&
             FindOrderLikeThat(ROT_MOVE_RETURN)) {
        // A temporary passing pocket can fill up after it was chosen. End only
        // the sidestep. ROT_MOVE_RETURN still owns the original destination.
        StopMoving();
    }
    else if ((precise_turn || local) && stalled >= 1800 && Mods::switches().local_navigation &&
             remaining <= POW2(GLOBAL_SCALE_MOVE) && !GetCaptureFactory() && !IsDriven() &&
             (globalend || (m_MovePathCur + 3 == m_MovePathCnt &&
                 m_MovePath[m_MovePathCnt - 1] == CPoint(m_DesX, m_DesY) &&
                 m_MovePath[m_MovePathCur + 1].Dist2(m_MovePath[m_MovePathCnt - 1]) == 1 &&
                 POW2(m_PosX - (m_DesX + 2) * GLOBAL_SCALE_MOVE) +
                 POW2(m_PosY - (m_DesY + 2) * GLOBAL_SCALE_MOVE) <= POW2(GLOBAL_SCALE_MOVE))) &&
             (g_MatrixMap->GetTime() / LOGIC_TAKT_PERIOD + GetSimId()) % 10 == 0 &&
             !g_MatrixMap->PlaceIsEmpty(m_Unit[0].u1.s1.m_Kind - 1, ROBOT_MOVECELLS_PER_SIZE, m_DesX, m_DesY, this)) {
        // A group can reissue a resumed move as an ordinary move between two allies.
        // The last grid turn can be blocked too. Finish in place without snapping through allies.
        // PLIsToPlace checks the assigned cell once the low-level move ends.
        auto *env = GetEnv();
        if (env->m_Place < 0 && env->m_PlaceAdd == CPoint(m_DesX, m_DesY))
            env->m_PlaceAdd = CPoint(GetMapPosX(), GetMapPosY());
        StopMoving();
    }
    else if (precise_turn && stalled >= 1800 && !globalend && Mods::switches().local_navigation &&
             POW2(m_PosX - (m_DesX + 2) * GLOBAL_SCALE_MOVE) +
             POW2(m_PosY - (m_DesY + 2) * GLOBAL_SCALE_MOVE) > POW2(GLOBAL_SCALE_MOVE) &&
             !IsDriven() && !GetCaptureFactory() && m_OrdersList[0].GetOrderType() == ROT_MOVE_TO &&
             !FindOrderLikeThat(ROT_MOVE_RETURN)) {
        // The sidestep is over. If a neighbour blocks a precise grid corner,
        // rejoin the regular route rather than retrying that corner forever.
        m_OrdersList[0].m_Param4 = 0;
        m_ZonePathCnt = m_MovePathCur = m_MovePathCnt = 0;
    }
    else if (local && stalled >= 900 && stalled - ms < 900 && remaining > POW2(20.f) &&
             m_ZoneCur >= 0 && m_ZonePathNext < m_ZonePathCnt && !GetCaptureFactory()) {
        // One local retry against actual positions. Keep the original deadline for a full replan.
        ZoneMoveCalc(true);
    }
    else if (stalled > 2000) {
        m_ZonePathCnt = 0;
        m_MovePathCur = 0;
        m_MovePathCnt = 0;
    }

    RChange(MR_Matrix | MR_Rotate | MR_Pos | MR_ShadowStencil | MR_ShadowProjGeom | MR_ShadowProjTex);
}

// void CMatrixRobotAI::LowOrderStop()
//{
//	m_LowOrder=0;
//	m_ZoneDes=-1;
//	m_ZonePathCnt=0;
//	m_ZonePathNext=-1;
////	m_ZoneNear=-1;
//	m_MovePathCnt=0;
//	m_MovePathCur=0;
//}

// void CMatrixRobotAI::LowOrderMoveTo(int mx,int my)
//{
//	LowOrderStop();
//	m_DesX=mx; m_DesY=my;
//	m_LowOrder=1;
//}

// void CMatrixRobotAI::MoveToRndBuilding()
//{
//	CMatrixMapStatic * ms=g_MatrixMap->m_StaticFirstNT;
//	while(ms) {
//		if(ms->GetObjectType()==OBJECT_TYPE_BUILDING && (g_MatrixMap->Rnd(0,10)<=5) /*&& ((CMatrixBuilding*)ms)->m_Kind !=
//0*/) {
//            if(((CMatrixBuilding *)ms)->m_Side != m_Side && !((CMatrixBuilding *)ms)->m_Busy){
//                CaptureFactory(((CMatrixBuilding *)ms));
//            }
///*
//			float x=GLOBAL_SCALE*(((CMatrixBuilding *)ms)->m_MapPos.x);
//			float y=GLOBAL_SCALE*(((CMatrixBuilding *)ms)->m_MapPos.y+3);
//
//            if(((x-m_PosX)*(x-m_PosX)+(y-m_PosY)*(y-m_PosY))>100*100) {
//				int mx=int(x/GLOBAL_SCALE);
//				int my=int(y/GLOBAL_SCALE);
//
//				g_MatrixMap->PlaceFindNear(m_Unit[0].m_Kind-1,4,mx,my);
//
//                MoveTo(mx, my);
//				break;
//			}
//*/
//        }else if(ms != this && ms->GetObjectType()==OBJECT_TYPE_ROBOTAI && (g_MatrixMap->Rnd(0,10)<=5)){
//			float x=(ms->AsRobot()->m_PosX);
//			float y=(ms->AsRobot()->m_PosY+30);
//
//          if(ms->AsRobot()->m_CurrState == ROBOT_SUCCESSFULLY_BUILD &&
//          ((x-m_PosX)*(x-m_PosX)+(y-m_PosY)*(y-m_PosY))>100*100)
//          {
//				int mx=int(x/GLOBAL_SCALE);
//				int my=int(y/GLOBAL_SCALE);
//
//				g_MatrixMap->PlaceFindNear(m_Unit[0].m_Kind-1,4,mx,my);
//
//                MoveTo(mx, my);
//				break;
//			}
//
//        }
//		ms=ms->m_NextNT;
//	}
//}

bool CMatrixRobotAI::Damage(
    EWeapon weap,
    const D3DXVECTOR3 &pos,
    [[maybe_unused]] const D3DXVECTOR3 &dir,
    int attacker_side,
    CMatrixMapStatic *attaker)
{
    DTRACE();

    if (m_CurrState == ROBOT_DIP)
        return true;
    DCP();

    bool friendly_fire = false;
    float damagek = 0.0;
    int idx = 0;

    if (weap == WEAPON_INSTANT_DEATH)
        goto inst_death;

    friendly_fire = (attacker_side != 0) && (attacker_side == m_Side);

    damagek =
            (friendly_fire || !g_MatrixMap->IsHumanSide(m_Side)) ? 1.0f : g_MatrixMap->EnemyDamageK(m_Side);
    if (friendly_fire && g_MatrixMap->IsHumanSide(m_Side))
        damagek = damagek * g_MatrixMap->m_Difficulty.k_friendly_fire;

    idx = Weap2Index(weap);
    if (weap == WEAPON_REPAIR) {
        m_HitPoint += friendly_fire ? g_Config.m_RobotDamages[idx].friend_damage : g_Config.m_RobotDamages[idx].damage;
        if (m_HitPoint > m_HitPointMax) {
            m_HitPoint = m_HitPointMax;
        }
        m_PB.Modify(m_HitPoint * m_MaxHitPointInversed);

        return false;
    }

#if (defined _DEBUG) && !(defined _RELDEBUG)
    if (attaker != NULL) {
        CMatrixMapStatic *ms = CMatrixMapStatic::GetFirstLogic();
        while (ms) {
            if (ms == attaker)
                break;
            ms = ms->GetNextLogic();
        }
        // A weapon can outlive its owner's logic updates: Terron becomes static
        // ruins before the final blast hits. It remains owned by the map.
        if (!ms && !g_MatrixMap->DebugContainsObject(attaker))
            debugbreak();
    }

#endif
    if (!friendly_fire && attaker != NULL && attaker->IsLiveCannon() && attaker->AsCannon()->GetSide() != GetSide()) {
        if (!GetEnv()->SearchEnemy(attaker))
            GetEnv()->AddToList(attaker);

        if ((!GetEnv()->m_TargetAttack || GetEnv()->m_TargetAttack->IsCannon()) &&
            (g_MatrixMap->GetTime() - GetEnv()->m_LastHitTarget) > 4000 &&
            (g_MatrixMap->GetTime() - GetEnv()->m_TargetChange) > 1000) {
            GetEnv()->UpdatePreviousAttackTarget();
            GetEnv()->m_TargetAttack = attaker;
            GetEnv()->m_TargetChange = g_MatrixMap->GetTime();
        }
    }

    CMatrixEffectWeapon::SoundHit(weap, pos);

    if (m_HitPoint > g_Config.m_RobotDamages[idx].mindamage) {
        float damage = damagek * float(friendly_fire ? g_Config.m_RobotDamages[idx].friend_damage
                                                     : g_Config.m_RobotDamages[idx].damage);
        if (weap == WEAPON_BIGBOOM)
            damage -= damage * m_BombProtect;
        m_HitPoint -= damage;

        if (m_HitPoint >= 0) {
            m_PB.Modify(m_HitPoint * m_MaxHitPointInversed);
        }
        else {
            m_PB.Modify(0);
        }
        if (!friendly_fire)
            m_MiniMapFlashTime = FLASH_PERIOD;

        if (FLAG(g_MatrixMap->m_Flags, MMFLAG_FLYCAM)) {
            if (attaker)
                g_MatrixMap->m_Camera.AddWarPair(this, attaker);
        }
    }

    if (weap == WEAPON_FLAMETHROWER) {
        MarkAblaze();
        m_LastDelayDamageSide = attacker_side;

        int ttl = GetAblazeTTL();
        ttl += 300;
        if (ttl > 5000)
            ttl = 5000;
        SetAblazeTTL(ttl);

        m_NextTimeAblaze = g_MatrixMap->GetTime();
    }
    else if (weap == WEAPON_LIGHTENING) {
        LowLevelStopFire();

        SwitchAnimation(ANIMATION_OFF);
        MarkShorted();
        m_LastDelayDamageSide = attacker_side;

        int ttl = GetShortedTTL();
        ttl += 500 - Float2Int(500.0f * m_LightProtect);
        int maxl = 3000 - Float2Int(3000.0f * m_LightProtect);
        if (ttl > maxl)
            ttl = maxl;

        SetShortedTTL(ttl);

        m_NextTimeShorted = g_MatrixMap->GetTime();
    }
    else {
        m_LastDelayDamageSide = DelayedDamage::kept_side(weap, m_LastDelayDamageSide);
    }

    if (m_HitPoint > 50) {
        if (weap != WEAPON_ABLAZE && weap != WEAPON_SHORTED && weap != WEAPON_LIGHTENING &&
            weap != WEAPON_FLAMETHROWER) {
            CMatrixEffect::CreateExplosion(pos, ExplosionRobotHit);
        }
    }
    else if (m_HitPoint > 0) {
    }
    else {  // if(m_HitPoint > 0){

        if (attacker_side != 0 && !friendly_fire) {
            g_MatrixMap->GetSideById(attacker_side)->IncStatValue(STAT_ROBOT_KILL);
        }

    inst_death:;
        if (SimLab::active())
            SimLab::note(std::format("robot-death id={} side={} source={} weapon={} friendly={}",
                                     GetSimId(), GetSide(), attacker_side, int(weap), friendly_fire));

        if (IsInPosition()) {
            g_MatrixMap->ShowPortrets();
        }

        for (int nC = 0; nC < m_WeaponsCnt; ++nC) {
            if (m_Weapons[nC].IsEffectPresent() && m_Weapons[nC].GetWeaponType() == WEAPON_BIGBOOM) {
                if (g_MatrixMap->IsHumanSide(GetSide())) {
                    if (const auto boom = ModHooks::hooks().auto_boom; Mods::switches().auto_boom && boom && boom(*this))
                        BigBoom(nC);
                }
                else {
                    float danager = 0.0f;
                    CMatrixMapStatic *ms = CMatrixMapStatic::GetFirstLogic();
                    for (; ms; ms = ms->GetNextLogic()) {
                        if (ms != this && ms->IsLiveRobot()) {
                            if ((POW2(ms->AsRobot()->m_PosX - m_PosX) + POW2(ms->AsRobot()->m_PosY - m_PosY)) <
                                POW2(m_Weapons[nC].GetWeaponDist() * 1.0f)) {
                                if (ms->GetSide() == GetSide())
                                    danager -= ms->AsRobot()->GetStrength();
                                else
                                    danager += ms->AsRobot()->GetStrength();
                            }
                        }
                        else if (ms->IsLiveCannon() && ms->AsCannon()->m_CurrState != CANNON_UNDER_CONSTRUCTION) {
                            if ((POW2(ms->AsCannon()->m_Pos.x - m_PosX) + POW2(ms->AsCannon()->m_Pos.y - m_PosY)) <
                                POW2(m_Weapons[nC].GetWeaponDist() * 1.0f)) {
                                if (ms->GetSide() == GetSide())
                                    danager -= ms->AsCannon()->GetStrength();
                                else
                                    danager += ms->AsCannon()->GetStrength();
                            }
                        }
                    }

                    if (danager > 0.0f) {
                        BigBoom(nC);
                    }
                }
                break;
            }
        }

        ResetMustDie();  // to avoid MUST_DIE flag checking... robot already dieing...

        //    } else {
        DCP();

        ReleaseMe();
        DCP();
        CMatrixEffect::CreateExplosion(GetGeoCenter(), ExplosionRobotBoom, true);
        CMatrixEffect::CreateLandscapeSpot(NULL, *(D3DXVECTOR2 *)&GetGeoCenter(), FSRND(M_PI), 4 + FRND(2),
                                           SPOT_VORONKA);

        DCP();
        ClearSelection();

        DCP();
        m_ShadowType = SHADOW_OFF;
        RChange(MR_ShadowProjGeom | MR_ShadowStencil);
        RNeed(MR_ShadowProjGeom | MR_ShadowStencil);
        DCP();
        for (int i = 0; i < m_UnitCnt; ++i) {
            m_Unit[i].PrepareForDIP();
        }

        DCP();

        if (m_Unit[0].u1.s2.m_Kind == RUK_CHASSIS_ANTIGRAVITY && m_Unit[0].m_Type == MRT_CHASSIS) {
            m_ChassisData.u1.s1.m_LStream->Release();
            m_ChassisData.u1.s1.m_RStream->Release();
        }
        DCP();

        bool cstay = FRND(1) < 0.5f;
        if (IsDisableManual()) {
            if (GetBase()) {
                if (m_CurrState == ROBOT_BASE_MOVEOUT || m_CurrState == ROBOT_IN_SPAWN)
                    GetBase()->ResetSpawningBot();  // killing bo always close base
                GetBase()->Close();
            }
            cstay = false;
        }

        if (FLAG(m_ObjectState, ROBOT_FLAG_ONWATER))
            cstay = false;

        DCP();
        SwitchAnimation(ANIMATION_OFF);
        m_CurrState = ROBOT_DIP;

        bool onair = false;

        float z = g_MatrixMap->GetZ(m_Unit[0].m_Matrix._41, m_Unit[0].m_Matrix._42);
        if (z + GetRadius() < m_Unit[0].m_Matrix._43) {
            // on air
            onair = true;
        }
        DCP();

        m_Unit[0].u1.s2.m_TTL = FRND(3000) + 2000;
        m_Unit[0].u1.s2.m_Pos.x = m_Unit[0].m_Matrix._41;
        m_Unit[0].u1.s2.m_Pos.y = m_Unit[0].m_Matrix._42;
        m_Unit[0].u1.s2.m_Pos.z = m_Unit[0].m_Matrix._43;
        DCP();

        if (cstay && !onair) {
            m_Unit[0].u1.s2.m_dp = 0;
            m_Unit[0].u1.s2.m_dy = 0;
            m_Unit[0].u1.s2.m_dr = 0;
            m_Unit[0].u1.s2.m_Velocity = D3DXVECTOR3(0, 0, 0);
        }
        else {
            m_Unit[0].u1.s2.m_dp = FSRND(0.0005f);
            m_Unit[0].u1.s2.m_dy = FSRND(0.0005f);
            m_Unit[0].u1.s2.m_dr = FSRND(0.0005f);
            if (onair) {
                m_Unit[0].u1.s2.m_Velocity = D3DXVECTOR3(FSRND(0.08f), FSRND(0.08f), FSRND(0.1f));
            }
            else {
                m_Unit[0].u1.s2.m_Velocity = D3DXVECTOR3(0, 0, 0.1f);
            }
        }

        DCP();
        m_Unit[0].Smoke().effect = NULL;
        CMatrixEffect::CreateSmoke(&m_Unit[0].Smoke(), m_Unit[0].u1.s2.m_Pos, m_Unit[0].u1.s2.m_TTL + 100000, 1600, 80, 0xCF303030,
                                   false, 1.0f / 30.0f);

        for (int i = 1; i < m_UnitCnt; ++i) {
            m_Unit[i].Smoke().effect = NULL;
            if (m_Unit[i].m_Type == MRT_ARMOR) {
                m_Unit[i].u1.s2.m_TTL = 0;
                continue;
            }

            m_Unit[i].u1.s2.m_dp = FSRND(0.005f);
            m_Unit[i].u1.s2.m_dy = FSRND(0.005f);
            m_Unit[i].u1.s2.m_dr = FSRND(0.005f);
            if (onair) {
                m_Unit[i].u1.s2.m_Velocity = D3DXVECTOR3(FSRND(0.08f), FSRND(0.08f), FSRND(0.1f));
            }
            else {
                m_Unit[i].u1.s2.m_Velocity = D3DXVECTOR3(FSRND(0.08f), FSRND(0.08f), 0.1f);
            }

            m_Unit[i].u1.s2.m_TTL = FRND(3000) + 2000;
            m_Unit[i].u1.s2.m_Pos.x = m_Unit[i].m_Matrix._41;
            m_Unit[i].u1.s2.m_Pos.y = m_Unit[i].m_Matrix._42;
            m_Unit[i].u1.s2.m_Pos.z = m_Unit[i].m_Matrix._43;

            CMatrixEffect::CreateSmoke(&m_Unit[i].Smoke(), m_Unit[i].u1.s2.m_Pos, m_Unit[i].u1.s2.m_TTL + 100000, 1600, 80,
                                       0xCF303030, false, 1.0f / 30.0f);
        }
        DecorHeadBreak(onair);

        DCP();
        return true;
    }
    return false;
}

#ifdef _DEBUG
void CMatrixRobotAI::Draw(void) {
    // if(m_CurrState != ROBOT_DIP) {
    //    CPoint tp;
    //    if(!GetMoveToCoords(tp)) {
    //        tp.x=m_MapX; tp.y=m_MapY;
    //    }

    //    D3DXVECTOR3 v1,v2,v3,v4;
    //    v1.x=tp.x*GLOBAL_SCALE_MOVE; v1.y=tp.y*GLOBAL_SCALE_MOVE; v1.z=g_MatrixMap->GetZ(v1.x,v1.y)+1.0f;
    //    v2.x=(tp.x+4)*GLOBAL_SCALE_MOVE; v2.y=tp.y*GLOBAL_SCALE_MOVE; v2.z=g_MatrixMap->GetZ(v2.x,v2.y)+1.0f;
    //    v3.x=(tp.x+4)*GLOBAL_SCALE_MOVE; v3.y=(tp.y+4)*GLOBAL_SCALE_MOVE; v3.z=g_MatrixMap->GetZ(v3.x,v3.y)+1.0f;
    //    v4.x=(tp.x)*GLOBAL_SCALE_MOVE; v4.y=(tp.y+4)*GLOBAL_SCALE_MOVE; v4.z=g_MatrixMap->GetZ(v4.x,v4.y)+1.0f;

    //    CHelper::Create(1)->Triangle(v1,v2,v3,0x8000ff00);
    //    CHelper::Create(1)->Triangle(v1,v3,v4,0x8000ff00);
    //}

    // if(m_CurrState != ROBOT_DIP) {
    // if(m_ZonePathCnt>0) {
    //  for(int i=1;i<m_ZonePathCnt;i++) {
    //   D3DXVECTOR3 vfrom,vto;
    //   vfrom.x=GLOBAL_SCALE_MOVE*float(g_MatrixMap->m_RN.m_Zone[m_ZonePath[i-1]].m_Center.x)+GLOBAL_SCALE_MOVE/2;
    //   vfrom.y=GLOBAL_SCALE_MOVE*float(g_MatrixMap->m_RN.m_Zone[m_ZonePath[i-1]].m_Center.y)+GLOBAL_SCALE_MOVE/2;
    //   vfrom.z=g_MatrixMap->GetZ(vfrom.x,vfrom.y)+50.0f;

    //   vto.x=GLOBAL_SCALE_MOVE*float(g_MatrixMap->m_RN.m_Zone[m_ZonePath[i]].m_Center.x)+GLOBAL_SCALE_MOVE/2;
    //   vto.y=GLOBAL_SCALE_MOVE*float(g_MatrixMap->m_RN.m_Zone[m_ZonePath[i]].m_Center.y)+GLOBAL_SCALE_MOVE/2;
    //   vto.z=g_MatrixMap->GetZ(vto.x,vto.y)+50.0f;

    //            CHelper::Create(1)->Cone(vfrom,vto,0.5f,0.5f,0xffff0000,0xffff0000,6);
    //   CHelper::Create(1)->Cone(vto+(vfrom-vto)*0.1f,vto,1.5f,0.5f,0xffff0000,0xffffff00,6);
    //   CHelper::Create(1)->Cone(vto,vto-D3DXVECTOR3(0.0f,0.0f,50.0f),0.5f,0.5f,0xffff0000,0xffff0000,6);
    //  }
    // }

    // if(m_MovePathCnt>0) {
    //  for(int i=1;i<m_MovePathCnt;i++) {
    //   D3DXVECTOR3 vfrom,vto;
    //   vfrom.x=GLOBAL_SCALE_MOVE*m_MovePath[i-1].x+GLOBAL_SCALE_MOVE/2;
    //   vfrom.y=GLOBAL_SCALE_MOVE*m_MovePath[i-1].y+GLOBAL_SCALE_MOVE/2;
    //   vfrom.z=g_MatrixMap->GetZ(vfrom.x,vfrom.y)+2.0f;//+GLOBAL_SCALE_MOVE;

    //   vto.x=GLOBAL_SCALE_MOVE*m_MovePath[i].x+GLOBAL_SCALE_MOVE/2;
    //   vto.y=GLOBAL_SCALE_MOVE*m_MovePath[i].y+GLOBAL_SCALE_MOVE/2;
    //   vto.z=g_MatrixMap->GetZ(vto.x,vto.y)+2.0f;//+GLOBAL_SCALE_MOVE;

    //   CHelper::Create(1)->Cone(vfrom,vto,0.5f,0.5f,0xffffffff,0xffff0000,6);
    //  }
    // }

    //}
    CMatrixRobot::Draw();
}
#endif

void CMatrixRobotAI::RobotSpawn(CMatrixBuilding *pBase) {
    DTRACE();

    SetBase(pBase);
    pBase->SetSpawningBot();

    CMatrixSideUnit *side = g_MatrixMap->GetSideById(pBase->m_Side);

    SETFLAG(m_ObjectState, ROBOT_FLAG_DISABLE_MANUAL);
    if (IsCrazy()) {
        InitMaxHitpoint(1000000.0f);
        m_Team = 0;

        SETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);

        side->AssignPlace(this, g_MatrixMap->GetRegion(CPoint(int(pBase->m_Pos.x / GLOBAL_SCALE_MOVE),
                                                              int(pBase->m_Pos.y / GLOBAL_SCALE_MOVE))));
        if (GetEnv()->m_Place < 0)
            side->PGOrderAttack(
                    side->RobotToLogicGroup(this),
                    CPoint(int(pBase->m_Pos.x / GLOBAL_SCALE_MOVE), int(pBase->m_Pos.y / GLOBAL_SCALE_MOVE)), NULL);
        else
            side->PGOrderAttack(side->RobotToLogicGroup(this), g_MatrixMap->m_RN.GetPlace(GetEnv()->m_Place)->m_Pos,
                                NULL);

        RESETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);
    }
    else {
        if (!g_MatrixMap->IsHumanSide(side->m_Id)) {
            m_Team = side->ClacSpawnTeam(g_MatrixMap->GetRegion(CPoint(Float2Int(pBase->m_Pos.x / GLOBAL_SCALE_MOVE),
                                                                       Float2Int(pBase->m_Pos.x / GLOBAL_SCALE_MOVE))),
                                         m_Unit[0].u1.s1.m_Kind - 1);
            /*        int minr=side->m_Team[m_Team].m_RobotCnt;
                for(int i=1;i<side->m_TeamCnt;i++) {
                    if(side->m_Team[i].m_RobotCnt<minr) {
                        minr=side->m_Team[i].m_RobotCnt;
                        m_Team=i;
                    }
                    }*/
        }
        else {
            m_Team = 0;

            SETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);

            if (const auto rally = ModHooks::hooks().rally_spawn;
                Mods::switches().rally_point && rally && rally(*this, *pBase))
                return;  // (RallyPoint, the rally point mod: sent to the base's point)

            side->AssignPlace(this, g_MatrixMap->GetRegion(CPoint(int(pBase->m_Pos.x / GLOBAL_SCALE_MOVE),
                                                                  int(pBase->m_Pos.y / GLOBAL_SCALE_MOVE))));
            if (GetEnv()->m_Place < 0)
                side->PGOrderAttack(
                        side->RobotToLogicGroup(this),
                        CPoint(int(pBase->m_Pos.x / GLOBAL_SCALE_MOVE), int(pBase->m_Pos.y / GLOBAL_SCALE_MOVE)), NULL);
            else
                side->PGOrderAttack(side->RobotToLogicGroup(this), g_MatrixMap->m_RN.GetPlace(GetEnv()->m_Place)->m_Pos,
                                    NULL);

            RESETFLAG(g_MatrixMap->m_Flags, MMFLAG_SOUND_ORDER_ATTACK_DISABLE);
        }
        if (m_Side != 0)
            g_MatrixMap->GetSideById(m_Side)->IncStatValue(STAT_ROBOT_BUILD);
    }

    m_CurrState = ROBOT_IN_SPAWN;
    pBase->Open();
}
///////////////////////////////////////////////////////////////////////////////////////////////////////////
void CMatrixRobotAI::RotateHull(const D3DXVECTOR3 &dest) {
    D3DXVECTOR3 destDirN(0, 0, 0), destDir(0, 0, 0);

    destDir = dest - D3DXVECTOR3(m_PosX, m_PosY, 0);
    const bool driven = IsDriven();
    if (driven && D3DXVec3LengthSq(&destDir) < MIN_ROT_DIST * MIN_ROT_DIST) {
        destDirN = m_HullForward;
    }
    else {
        destDir.z = 0;
        D3DXVec3Normalize(&destDirN, &destDir);
    }
    float cos3 = m_HullForward.x * destDirN.x + m_HullForward.y * destDirN.y;

    float angle3 = (float)acos(cos3);

    float cos1 = m_HullForward.x * m_Forward.x + m_HullForward.y * m_Forward.y;
    float angle1 = (float)acos(cos1);

    D3DXVECTOR3 vec(m_Unit[0].m_Matrix._11, m_Unit[0].m_Matrix._12, 0);
    D3DXVec3Normalize(&vec, &vec);
    float cos2 = m_HullForward.x * vec.x + m_HullForward.y * vec.y;

    if (driven) {
        bool dchanged = false;
        if (fabs(angle3) >= GRAD2RAD(HULL_ROT_S_ANGL)) {
            float cosmos = destDirN.x * (-m_HullForward.y) + destDirN.y * (m_HullForward.x);
            if (cosmos < 0 && m_PrevTurnSign == 1) {
                m_PrevTurnSign = 0;
                dchanged = true;
            }
            else if (cosmos > 0 && m_PrevTurnSign == 0) {
                m_PrevTurnSign = 1;
                dchanged = true;
            }
        }

        m_HullRotCnt++;

        if (dchanged && m_HullRotCnt >= HULL_ROT_TAKTS) {
            if (m_Side == PLAYER_SIDE) PlayHullSound();  // the driver's own robot only
            m_HullRotCnt = 0;
        }
    }

    if (fabs(angle3) >= GRAD2RAD(160)) {
        auto tmp = m_HullForward + Vec3Truncate((destDirN - m_HullForward), m_maxHullSpeed * 3);
        D3DXVec3Normalize(&m_HullForward, &tmp);
    }
    else {
        auto tmp = m_HullForward + Vec3Truncate((destDirN - m_HullForward), m_maxHullSpeed);
        D3DXVec3Normalize(&m_HullForward, &tmp);
    }

    if (fabs(angle1) >= MAX_HULL_ANGLE) {
        D3DXMATRIX rotMat;
        if (cos2 > 0) {
            D3DXMatrixRotationZ(&rotMat, -(MAX_HULL_ANGLE));
        }
        else {
            D3DXMatrixRotationZ(&rotMat, MAX_HULL_ANGLE);
        }
        D3DXVec3TransformCoord(&m_HullForward, &m_Forward, &rotMat);
    }

    RChange(MR_Matrix | MR_ShadowProjTex | MR_ShadowStencil);
}

bool CMatrixRobotAI::RotateRobot(const D3DXVECTOR3 &dest, float *rotateangle) {
    RChange(MR_Matrix | MR_ShadowProjTex | MR_ShadowStencil);

    // SwitchAnimation(ANIMATION_ROTATE);
    // m_RotSpeed = m_GroupSpeed;

    D3DXVECTOR3 destDirN(0, 0, 0), destDir(0, 0, 0), forward(0, 0, 0);

    float rot_speed = m_maxRotationSpeed * m_SyncMul;

    destDir = dest - D3DXVECTOR3(m_PosX, m_PosY, 0);
    destDir.z = 0;
    D3DXVec3Normalize(&destDirN, &destDir);
    forward = m_Forward;
    forward.z = 0;
    D3DXVec3Normalize(&forward, &forward);

    float cos1 = forward.x * destDirN.x + forward.y * destDirN.y;
    if (cos1 > 1.0f)
        cos1 = 1.0f;
    else if (cos1 < -1.0f)
        cos1 = -1.0f;
    float angle1 = (float)acos(cos1);

    // DM(L"Rotate",std::wstring().Format(L"cos1=<f> angle1=<f>",cos1,angle1).Get());

    if (rotateangle)
        *rotateangle = angle1;

    //    D3DXVECTOR3 vec(m_Unit[0].m_Matrix._11, m_Unit[0].m_Matrix._12, 0);
    D3DXVECTOR3 vec(forward.y, -forward.x, 0);
    D3DXVec3Normalize(&vec, &vec);
    float rotDir = destDirN.x * vec.x + destDirN.y * vec.y;

    // TruncFloat(
    if (angle1 /**ToGrad*/ <= rot_speed /*&& rotDir < 1*/) {
        m_Forward = destDirN;
        m_Velocity = m_Forward * D3DXVec3Length(&m_Velocity);
        return true;
    }

    if (fabs(angle1 - rot_speed) < 0.001) {
        forward = destDirN;
    }
    else if (rotDir > 0) {
        D3DXMATRIX rotMat;
        D3DXMatrixRotationZ(&rotMat, -rot_speed);
        D3DXVec3TransformCoord(&forward, &forward, &rotMat);
    }
    else {
        D3DXMATRIX rotMat;
        D3DXMatrixRotationZ(&rotMat, rot_speed);
        D3DXVec3TransformCoord(&forward, &forward, &rotMat);
    }

    /*    if(fabs(angle1) > GRAD2RAD(100)){
            D3DXMATRIX rotMat;
            if(rotDir > 0){
                D3DXMatrixRotationZ(&rotMat, -m_maxRotationSpeed);
            }else{
                D3DXMatrixRotationZ(&rotMat, m_maxRotationSpeed);
            }
            D3DXVec3TransformCoord(&forward, &forward, &rotMat);
        }else{
            D3DXVec3Normalize(&forward, &(forward + Vec3Truncate((destDirN - forward), m_maxRotationSpeed)));
        }*/
    m_Forward = forward;

    // CHelper::Create(1, 0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 0), D3DXVECTOR3(m_PosX, m_PosY, 0)+ destDirN*100,
    // 0xffff0000, 0xffff0000); CHelper::Create(1, 0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 0), D3DXVECTOR3(m_PosX, m_PosY,
    // 0)+ m_Forward*100, 0xffffffff, 0xffffffff);

    //    cos1 = forward.x * destDirN.x + forward.y * destDirN.y;
    //    if(cos1>1.0f) cos1=1.0f;
    //    else if(cos1<-1.0f) cos1=-1.0f;
    //    angle1 = (float)acos(cos1);

    m_Velocity = forward * D3DXVec3Length(&m_Velocity);

    // static float a = 360;
    // if(TruncFloat(angle1*ToGrad) < a)
    //    a = TruncFloat(angle1*ToGrad);

    // if(a == 0)
    //    a = 360;

    // g_MatrixMap->m_DI.T(L"angle", std::wstring(a));

    //    if(angle1*ToGrad <= 1/* && rotDir < 1*/){
    //        return true;
    //	}

    return false;
}

bool CMatrixRobotAI::Seek(const D3DXVECTOR3 &dest, bool &rotate, bool end_path, bool back, const D3DXVECTOR3 *along,
                          float speed_k) {
    float rangle = 0.0;
    rotate = true;
    if (m_CurrState != ROBOT_BASE_MOVEOUT && !back && !along) {
        if (RotateRobot(dest, &rangle)) {
            rotate = false;
            rangle = 0.0f;
        }
    }
    else
        rotate = false;

    D3DXVECTOR3 forward = m_Forward;
    forward.z = 0;
    D3DXVec3Normalize(&forward, &forward);

    // The share of the way that goes forward, for the slope below.
    const float ahead = along ? D3DXVec3Dot(along, &forward) : 1.0f;
    if (back)
        forward = -forward;
    if (along)
        forward = *along;

    D3DXVECTOR3 destDir = dest - D3DXVECTOR3(m_PosX, m_PosY, 0);
    float destLength = D3DXVec3Length(&destDir);

    if (m_CollAvoid.x != 0.0f || m_CollAvoid.y != 0.0f) {
        ASSERT(1);
    }

    if (m_GroupSpeed <= 0.001f)
        m_GroupSpeed = m_maxSpeed;

    float k = (FLAG(m_ObjectState, ROBOT_FLAG_ONWATER) ? m_SpeedWaterCorr : 1.0f) * speed_k;

    float slope;
    if (back) {
        D3DXVECTOR3 f(-(*(D3DXVECTOR3 *)&m_Core->m_Matrix._21));
        auto tmp = D3DXVECTOR3(0, 0, 1);
        slope = D3DXVec3Dot(&tmp, &f);
    }
    else {
        auto tmp = D3DXVECTOR3(0, 0, 1);
        slope = D3DXVec3Dot(&tmp, (D3DXVECTOR3 *)&m_Core->m_Matrix._21) * ahead;
    }

    if (slope >= 0) {
        if (slope >= m_SpeedSlopeCorrUp)
            k = 0;
        else {
            k *= LERPFLOAT(slope / m_SpeedSlopeCorrUp, 1.0, 0.0f);
        }
    }
    else if (slope < 0) {
        k *= LERPFLOAT(-slope, 1.0f, m_SpeedSlopeCorrDown);
    }

    if ((destLength - std::min(m_GroupSpeed, m_ColSpeed)) < 0.001f) {
        m_Velocity = destDir * k;
        m_Speed = destLength * k;
    }
    else {
        m_Speed = k * std::min(m_GroupSpeed, m_ColSpeed);
        if (end_path) {
            float t = std::min(1.0f, destLength / 20.0f);
            t *= std::min(1.0f, (1.0f - rangle / pi_f));
            m_Speed = m_Speed * t;
        }
        // A short intermediate segment can be smaller than the chassis turning
        // radius. Turn in place until forward motion closes the gap.
        if (rotate && Mods::switches().local_navigation && !IsDriven() &&
            !PreciseMove(m_OrdersList[0].m_Param4) &&
            m_MovePathCur + 1 < m_MovePathCnt && m_OrdersList[0].GetOrderType() == ROT_MOVE_TO) {
            const float toward = forward.x * destDir.x + forward.y * destDir.y;
            if (toward <= 0.f)
                m_Speed = 0.f;
            else if (!end_path && toward < destLength * .707107f)
                m_Speed *= toward / (destLength * .707107f);
        }
        m_Velocity = forward * m_Speed;
    }
    return true;
}

// bool CMatrixRobotAI::Seek(const D3DXVECTOR3 &dest,bool end_path)
//{
//	if(m_GroupSpeed == 0)
//        m_GroupSpeed = m_maxSpeed;
//    //D3DXVECTOR3 oldv = D3DXVECTOR3(m_PosX, m_PosY, 0) + m_Velocity;
//    //D3DXVECTOR3 ovel = m_Velocity;
//
//    D3DXVECTOR3 desired_velocity(0,0,0), SteeringN(0,0,0), destDir(0,0,0), destDirN(0,0,0), destRot(0,0,0);
//	bool accelerating = false;
//
//	destDir = dest - D3DXVECTOR3(m_PosX, m_PosY, 0);
//    float destLength=D3DXVec3Length(&destDir);
//
//    if(m_CollAvoid.x != 0 || m_CollAvoid.y != 0){
//        destDirN = m_CollAvoid;
//        //CHelper::Create(1, 0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50), D3DXVECTOR3(m_PosX, m_PosY, 0) +
//        D3DXVECTOR3(m_CollAvoid.x*100.0f, m_CollAvoid.y*100.0f, 50),0xffffffff, 0xffff0000);
//    }else{
//        D3DXVec3Normalize(&destDirN, &destDir);
//}
//
//
//    destRot = D3DXVECTOR3(m_PosX, m_PosY, 0) + destDirN * destLength;
//    if(m_CurrState == ROBOT_BASE_MOVEOUT){
//		desired_velocity = m_Forward;
//		accelerating = true;
//    }else{
//		desired_velocity = destDirN;
//		accelerating = false;
//    }
//
//    m_GroupSpeed=m_maxSpeed;
//
//    desired_velocity *= /*m_maxSpeed*/m_GroupSpeed;
//    desired_velocity.z = 0;
//
//    D3DXVECTOR3 steering = desired_velocity - m_Velocity;
//	D3DXVECTOR3 accel = Vec3Truncate(steering, m_maxForce) / m_RobotMass;
//
//	D3DXVec3Normalize(&SteeringN, &(m_Velocity + accel));
//
//    float rangle=0.0f;
//
//	m_Velocity.z = 0;
//    if(m_CurrState == ROBOT_BASE_MOVEOUT/* || RotateRobot(destRot)*/){
//        m_Velocity = Vec3Truncate(m_Velocity + accel, /*m_maxSpeed*/m_GroupSpeed);
//    }else{
//        float mspeed=m_GroupSpeed;
//
//        bool rot = false;
//        float len = CalcPathLength();//D3DXVec3Length(&destDir);
//        if(len > COLLIDE_BOT_R*3){
//            if((m_CollAvoid.x == 0 && m_CollAvoid.y == 0)){
//                if(RotateRobot(dest,&rangle)){
//                    rot = true;
//                }else{
//                    m_Velocity = Vec3Truncate(m_Velocity + Vec3Truncate((m_Forward - m_Velocity),
//                    m_maxForce)/m_RobotMass, m_GroupSpeed); if(end_path) m_Velocity = Vec3Truncate(m_Velocity,
//                    max(0.01f,m_GroupSpeed*min(1.0f,destLength/(GLOBAL_SCALE_MOVE*1.5f))));
//                }
//            }
//        }else if(len > COLLIDE_BOT_R*0.5f){
//            rot = RotateRobot(dest);
//            if(!rot){
//                return false;
//            }
//        }else{
//            rot = true;
//        }
//
//        if(rot){
//            if(!end_path) m_Velocity = Vec3Truncate(m_Velocity + accel, /*m_maxSpeed*/m_GroupSpeed);
//            else {
////if(rangle<-pi || rangle>pi) {
////    ASSERT(1);
////}
////DM(L"Velocity",std::wstring().Format(L"mul=<f> Vel=<f>,<f>,<f>",rangle,m_Velocity.x,m_Velocity.y,m_Velocity.z).Get());
//                rangle=1.0f+(fabs(rangle)/pi)*2.0f;
//                m_Velocity = Vec3Truncate(m_Velocity + accel,
//                max(0.1f,m_GroupSpeed*min(1.0f,destLength/(GLOBAL_SCALE_MOVE*2.0f*rangle))));
//            }
//        }
//    }
////
//    //D3DXVECTOR3 newv = D3DXVECTOR3(m_PosX, m_PosY, 0) + m_Velocity;
//
//    //D3DXVECTOR3 dv = newv - oldv;
//    //dv *= m_SyncMul;
//    //m_Velocity = ovel + dv;
//
//
////
//    m_Speed = D3DXVec3Length(&m_Velocity);
//    D3DXVECTOR3 vvv(0,0,0);
//    D3DXVec3Normalize(&vvv, &m_Velocity);
//
//
//    if (!IS_ZERO_VECTOR(vvv)){
//	    m_Forward = vvv;
//    }
//
//    return true;
//
//}

void CMatrixRobotAI::LowLevelMove(int ms, const D3DXVECTOR3 &dest, bool robot_coll, bool obst_coll, bool end_path,
                                  bool back, const D3DXVECTOR3 *along, float speed_k) {
    SimProfile::Scope profile(SimProfile::Movement);
    bool rotate = false;
    bool vel = Seek(dest, rotate, end_path, back, along, speed_k);

    m_Cols = 0;
    D3DXVECTOR3 r(0, 0, 0), o(0, 0, 0), result_coll(0, 0, 0), tmp_vel(0, 0, 0);

    if (!vel) {
        tmp_vel = m_Velocity;
        m_Velocity = D3DXVECTOR3(0, 0, 0);
    }

    D3DXVECTOR3 genetic_mutated_velocity = m_Velocity * m_SyncMul;

    if (robot_coll) {
        r = RobotToObjectCollision(genetic_mutated_velocity, ms);
#ifdef _SUB_BUG
        CHelper::Create(1, 0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
                                    D3DXVECTOR3(m_PosX, m_PosY, 0) + D3DXVECTOR3(r.x * 100, r.y * 100, 50), 0xffffffff,
                                    0xff00ff00);
#endif
        result_coll = r;
    }
    if (obst_coll) {
        o = SphereRobotToAABBObstacleCollision(r, genetic_mutated_velocity);
        if (!m_Cols) {
            WallAvoid(o, dest);
        }
#ifdef _SUB_BUG
        CHelper::Create(1, 0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
                                    D3DXVECTOR3(m_PosX, m_PosY, 0) + D3DXVECTOR3(o.x * 100, o.y * 100, 50), 0xffffffff,
                                    0xff0000ff);
#endif
        result_coll = r + o;
    }

#ifdef _SUB_BUG
    if (this == g_MatrixMap->GetPlayerSide()->GetArcadedObject()) {
        g_MatrixMap->m_DI.T(L"pos_x", std::wstring(m_PosX));
        g_MatrixMap->m_DI.T(L"pos_y", std::wstring(m_PosY));
        g_MatrixMap->m_DI.T(L"geo_x", std::wstring(m_Core->m_GeoCenter.x));
        g_MatrixMap->m_DI.T(L"geo_y", std::wstring(m_Core->m_GeoCenter.y));
        g_MatrixMap->m_DI.T(L"m_Velocity", std::wstring(D3DXVec3Length(&m_Velocity)));
        //        g_MatrixMap->m_DI.T(L"genetic_mutated_velocity", std::wstring(D3DXVec3Length(&genetic_mutated_velocity)));
        g_MatrixMap->m_DI.T(L"result_coll", std::wstring(D3DXVec3Length(&result_coll)));
    }
    CHelper::Create(1, 0)->Line(
            D3DXVECTOR3(m_PosX, m_PosY, 50),
            D3DXVECTOR3(m_PosX, m_PosY, 0) + D3DXVECTOR3(m_Velocity.x * 100, m_Velocity.y * 100, 50), 0xffffffff,
            0xffffff00);
// CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50), D3DXVECTOR3(m_PosX, m_PosY, 0) + D3DXVECTOR3(100,
// 0,50),0xffffffff, 0xff00ff00); CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50), D3DXVECTOR3(m_PosX, m_PosY,
// 0) + D3DXVECTOR3(0, 100,50),0xffffffff, 0xffff00ff); CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
// D3DXVECTOR3(m_PosX, m_PosY, 0) + D3DXVECTOR3(result_coll.x*100, result_coll.y*100,50),0xffffffff, 0xffff0000);
#endif

    m_MovePathDistFollow += sqrt(
            float(POW2(genetic_mutated_velocity.x + result_coll.x) + POW2(genetic_mutated_velocity.y + result_coll.y)));

    RChange(MR_Matrix | MR_ShadowProjGeom);

    m_PosX += genetic_mutated_velocity.x + result_coll.x;
    m_PosY += genetic_mutated_velocity.y + result_coll.y;

    if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC) {
        if (rotate || result_coll.x != 0 || result_coll.y != 0 || GetColsWeight2() ||
            (end_path && (POW2(dest.x - m_PosX) + POW2(dest.y - m_PosY)) < POW2(GLOBAL_SCALE_MOVE))) {
            if (!FLAG(m_ObjectState, ROBOT_FLAG_COLLISION)) {
                SETFLAG(m_ObjectState, ROBOT_FLAG_COLLISION);
            }
        }
        else {
            if (FLAG(m_ObjectState, ROBOT_FLAG_COLLISION)) {
                RESETFLAG(m_ObjectState, ROBOT_FLAG_COLLISION);
                FirstLinkPneumatic();
            }
        }
    }

    // DM(L"RC",std::wstring().Format(L"rotate=<i> result_coll=<i> GetColsWeight2=<i> end_path=<i> ROBOT_FLAG_COLLISION=<i>",
    //        int(rotate),
    //        int(result_coll.x != 0 || result_coll.y != 0),
    //        int(GetColsWeight2()),
    //        (end_path && (POW2(dest.x-m_PosX)+POW2(dest.y-m_PosY))<POW2(GLOBAL_SCALE_MOVE)),
    //        FLAG(m_RobotFlags,ROBOT_FLAG_COLLISION)
    //        ).Get());

    //    m_MovePathDistFollow+=sqrt(float(POW2(genetic_mutated_velocity.x +
    //    result_coll.x)+POW2(genetic_mutated_velocity.y + result_coll.y)));

    //    m_PosX += genetic_mutated_velocity.x + result_coll.x;
    //    m_PosY += genetic_mutated_velocity.y + result_coll.y;

    if (!vel) {
        m_Velocity = tmp_vel;
    }
    JoinToGroup();
}

void CMatrixRobotAI::LowLevelDecelerate(int ms, bool robot_coll, bool obst_coll) {
    DTRACE();

    Decelerate();
    m_Cols = 0;
    D3DXVECTOR3 r(0, 0, 0), o(0, 0, 0), result_coll(0, 0, 0);

    D3DXVECTOR3 genetic_mutated_velocity = m_Velocity * m_SyncMul;

    if (robot_coll) {
        r = RobotToObjectCollision(genetic_mutated_velocity, ms);
        result_coll = r;
    }
    if (obst_coll) {
        o = SphereRobotToAABBObstacleCollision(r, genetic_mutated_velocity);
        result_coll = r + o;
    }

    if (result_coll.x != 0 || result_coll.y != 0) {
        SETFLAG(m_ObjectState, ROBOT_FLAG_COLLISION);
    }
    else {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_COLLISION);
        if (m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_PNEUMATIC) {
            FirstLinkPneumatic();
        }
    }

    m_PosX += genetic_mutated_velocity.x + result_coll.x;
    m_PosY += genetic_mutated_velocity.y + result_coll.y;
    JoinToGroup();
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////
void CMatrixRobotAI::Decelerate() {
    m_Velocity *= DECELERATION_FORCE;
    m_Speed = D3DXVec3Length(&m_Velocity);
    D3DXVECTOR3 vvv(0, 0, 0);
    D3DXVec3Normalize(&vvv, &m_Velocity);
    if (!IS_ZERO_VECTOR(vvv))
        m_Forward = vvv;
}

#if (defined _DEBUG) && !(defined _RELDEBUG)
void HelperT(D3DXVECTOR2 from, D3DXVECTOR2 to) {
    return;
    CHelper::Create(1, 0)->Line(D3DXVECTOR3(from.x, from.y, 2), D3DXVECTOR3(to.x, to.y, 2), 0xffffff00, 0xffffff00);

    auto tmp = to - from;
    D3DXVECTOR3 n{tmp.x, tmp.y, 0};
    D3DXVec3Normalize(&n, &n);

    CHelper::Create(1, 0)->Line(D3DXVECTOR3(to.x - n.y * 1.5f, to.y + n.x * 1.5f, 2),
                                D3DXVECTOR3(to.x + n.y * 1.5f, to.y - n.x * 1.5f, 2), 0xffffff00, 0xffffff00);
}
#endif

D3DXVECTOR3 CMatrixRobotAI::SphereRobotToAABBObstacleCollision(D3DXVECTOR3 &corr, const D3DXVECTOR3 &vel) {
    SimProfile::Scope profile(SimProfile::Collision);
    D3DXVECTOR2 robot_pos;
    D3DXVECTOR3 vCorrTotal(0, 0, 0);

    robot_pos.x = m_PosX + corr.x + vel.x;
    robot_pos.y = m_PosY + corr.y + vel.y;

    D3DXVECTOR3 oldpos = D3DXVECTOR3(robot_pos.x, robot_pos.y, 0);

    CPoint check_cell;

    int calc_for_x = -COLLIDE_FIELD_R * 2;
    int calc_for_y = -COLLIDE_FIELD_R * 2;
    BYTE corners[COLLIDE_FIELD_R + COLLIDE_FIELD_R][COLLIDE_FIELD_R + COLLIDE_FIELD_R];
    memset(corners, -1, sizeof(corners));

    for (int cnt = 0; cnt < 4; cnt++) {
        //        robot_pos.x += vCorrTotal.x;
        //        robot_pos.y += vCorrTotal.y;
        //        vCorrTotal*=0.0f;

        int col_cnt = 0;

        int x0 = TruncFloat(robot_pos.x * INVERT(GLOBAL_SCALE_MOVE)) - COLLIDE_FIELD_R;
        int y0 = TruncFloat(robot_pos.y * INVERT(GLOBAL_SCALE_MOVE)) - COLLIDE_FIELD_R;

        int x1 = x0 + (COLLIDE_FIELD_R * 2);
        int y1 = y0 + (COLLIDE_FIELD_R * 2);

        if (x1 < 0)
            break;
        if (y1 < 0)
            break;
        if (x0 > g_MatrixMap->m_SizeMove.x)
            break;
        if (y0 > g_MatrixMap->m_SizeMove.y)
            break;

        if (x0 < 0)
            x0 = 0;
        if (y0 < 0)
            y0 = 0;
        if (x1 > g_MatrixMap->m_SizeMove.x)
            x1 = g_MatrixMap->m_SizeMove.x;
        if (y1 > g_MatrixMap->m_SizeMove.y)
            y1 = g_MatrixMap->m_SizeMove.y;

        SMatrixMapMove *smm = g_MatrixMap->MoveGet(x0, y0);

        if (calc_for_x != x0 || calc_for_y != y0) {
            // recalc corners

            SMatrixMapMove *smm0 = smm;

            for (int y = y0; y < y1; ++y, smm0 += g_MatrixMap->m_SizeMove.x - (x1 - x0)) {
                for (int x = x0; x < x1; ++x, ++smm0) {
                    corners[x - x0][y - y0] = smm0->GetType(m_Unit[0].u1.s1.m_Kind - 1);
                }
            }

            calc_for_x = x0;
            calc_for_y = y0;
        }

        for (int y = y0; y < y1; ++y, smm += g_MatrixMap->m_SizeMove.x - (x1 - x0)) {
            for (int x = x0; x < x1; ++x, ++smm) {
                BYTE corner = corners[x - x0][y - y0];
                if (corner == 0xFF)
                    continue;

                D3DXVECTOR3 col = SphereToAABB(robot_pos, smm, CPoint(x, y),
                                               corner);  //, x >= (x1-COLLIDE_FIELD_R), y >= (y1-COLLIDE_FIELD_R));

                if (!IS_ZERO_VECTOR(col)) {
                    col.z = 0;

                    robot_pos.x += col.x;
                    robot_pos.y += col.y;

                    col_cnt++;
                }
            }
        }
    }

    //#ifdef _SUB_BUG
    // if(this == g_MatrixMap->GetPlayerSide()->GetArcadedObject()){
    //    g_MatrixMap->m_DI.T(L"col_cnt", std::wstring(col_cnt + m_Cols));
    //}
    //#endif

    // if(m_Cols+col_cnt > 2){
    //    m_Velocity *= 0;
    //    corr *= 0;
    //    vCorrTotal *= 0;
    //    return vCorrTotal;
    //}

    // float ct_len/*_sq*/ = D3DXVec3Length/*Sq*/(&vCorrTotal);
    // float c_len/*_sq*/ = D3DXVec3Length/*Sq*/(&corr);
    // float vel_len/*_sq*/ = D3DXVec3Length/*Sq*/(&m_Velocity);
    // float ctc_len/*_sq*/ = D3DXVec3Length/*Sq*/(&(vCorrTotal + corr));
    // float velc_len/*_sq*/ = D3DXVec3Length/*Sq*/(&(m_Velocity + corr));
    // float velct_len/*_sq*/ = D3DXVec3Length/*Sq*/(&(vCorrTotal + m_Velocity));

    // if(ct_len > vel_len){
    //    D3DXVec3Normalize(&vCorrTotal, &vCorrTotal);
    //    vCorrTotal *= vel_len;
    //}

    // if(velc_len > ct_len){
    //    D3DXVec3Normalize(&vCorrTotal, &vCorrTotal);
    //    vCorrTotal *= velc_len;
    //}

    // if(corr.x || corr.y){
    //    if(vel_len > ctc_len){
    //        D3DXVec3Normalize(&m_Velocity, &m_Velocity);
    //        m_Velocity *= ctc_len;
    //    }else if(velc_len > ctc_len){
    //        m_Velocity *= 0;
    //        corr *= 0;
    //        vCorrTotal *= 0;
    //    }else if(velct_len > c_len){
    //        m_Velocity *= 0;
    //        corr *= 0;
    //        vCorrTotal *= 0;
    //    }
    //}

    // if(ct_len > vel_len){
    //    //D3DXVec3Normalize(&vCorrTotal, &vCorrTotal);
    //    //vCorrTotal *= vel_len;
    //    if(corr.x || corr.y){
    //        if(vel_len > ctc_len){
    //            D3DXVec3Normalize(&m_Velocity, &m_Velocity);
    //            m_Velocity *= ctc_len;
    //        }else if(D3DXVec3Length(&(m_Velocity + corr)) > ct_len){
    //            m_Velocity *= 0;
    //            corr *= 0;
    //            vCorrTotal *= 0;
    //        }
    //    }
    //}

    // if(ct_len > vel_len){
    //    D3DXVec3Normalize(&vCorrTotal, &vCorrTotal);
    //    vCorrTotal *= vel_len;
    //}
    // if(corr.x || corr.y){
    //    ct_len = D3DXVec3Length/*Sq*/(&vCorrTotal);
    //    D3DXVec3Normalize(&vCorrTotal, &vCorrTotal);
    //    vCorrTotal *= ct_len + c_len;
    //}

    return D3DXVECTOR3(robot_pos.x, robot_pos.y, 0) - oldpos;  // vCorrTotal;
}

struct CollisionData {
    D3DXVECTOR3 result;
    CMatrixRobotAI *robot;
    D3DXVECTOR3 vel;
    bool stop;
    int ms;
    bool far_col;
    bool stalled;
};

namespace {

bool YieldPathIsClear(CMatrixRobotAI &robot, const CPoint &start, const CPoint &end) {
    const int mask = robot.m_Unit[0].u1.s1.m_Kind - 1;
    const int size = ROBOT_MOVECELLS_PER_SIZE;
    const int dx = end.x - start.x, dy = end.y - start.y;
    const int steps = std::max(std::abs(dx), std::abs(dy));
    for (int step = 1; step <= steps; ++step) {
        const int x = start.x + dx * step / steps, y = start.y + dy * step / steps;
        if (!g_MatrixMap->IsAbsenceWall(mask, size, x, y))
            return false;
    }
    return g_MatrixMap->PlaceIsEmpty(mask, size, end.x, end.y, &robot);
}

std::optional<YieldPlace> FindYieldPlace(CMatrixRobotAI &robot, const CMatrixRobotAI &requester,
                                         const D3DXVECTOR2 &direction, bool can_retreat, bool retry) {
    const CPoint start(robot.GetMapPosX(), robot.GetMapPosY());
    const D3DXVECTOR2 origin(requester.m_PosX, requester.m_PosY);
    // Collect neighbours once on a stalled retry, outside the collision callback.
    // A free endpoint alone can send the robot back into the same blocked gap.
    struct Neighbours {
        D3DXVECTOR2 offsets[32];
        int count = 0;
    } parked;
    const D3DXVECTOR2 here(robot.m_PosX, robot.m_PosY);
    if (retry) {
        g_MatrixMap->FindObjects(here, 11 * GLOBAL_SCALE_MOVE + 2 * COLLIDE_BOT_R, 1, TRACE_ROBOT, &robot,
            [](const D3DXVECTOR2 &center, CMatrixMapStatic *object, uintptr_t context) {
                auto &list = *reinterpret_cast<Neighbours *>(context);
                if (object->IsLiveRobot() && !object->AsRobot()->FindOrderLikeThat(ROT_MOVE_TO)) {
                    const auto *r = object->AsRobot();
                    list.offsets[list.count++] = D3DXVECTOR2(r->m_PosX, r->m_PosY) - center;
                }
                return list.count < 32;
            }, reinterpret_cast<uintptr_t>(&parked));
    }
    const auto clear = [&](const CPoint &candidate) {
        if (parked.count) {
            const auto leg = D3DXVECTOR2(candidate.x + 2.f, candidate.y + 2.f) * GLOBAL_SCALE_MOVE - here;
            const float length2 = D3DXVec2LengthSq(&leg);
            if (length2 < 1e-6f) return false;
            for (int i = 0; i < parked.count; ++i) {
                const auto &offset = parked.offsets[i];
                const float along = D3DXVec2Dot(&leg, &offset);
                if (along <= 0.f) continue;
                const auto gap = offset - leg * std::min(1.f, along / length2);
                if (D3DXVec2LengthSq(&gap) < POW2(2 * COLLIDE_BOT_R)) return false;
            }
        }
        return YieldPathIsClear(robot, start, candidate);
    };
    for (int radius = 1; radius <= 7; ++radius) {
        std::optional<CPoint> best;
        int best_distance = std::numeric_limits<int>::max();
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dy = -radius; dy <= radius; ++dy) {
                if (std::max(std::abs(dx), std::abs(dy)) != radius)
                    continue;
                const CPoint candidate(start.x + dx, start.y + dy);
                const auto center = D3DXVECTOR2(candidate.x + ROBOT_MOVECELLS_PER_SIZE * 0.5f,
                                               candidate.y + ROBOT_MOVECELLS_PER_SIZE * 0.5f) * GLOBAL_SCALE_MOVE;
                const auto delta = center - origin;
                const float along = D3DXVec2Dot(&delta, &direction);
                const float lateral = delta.x * direction.y - delta.y * direction.x;
                if (along < -COLLIDE_BOT_R || std::abs(lateral) < COLLIDE_BOT_R * 2.3f ||
                    dx * dx + dy * dy >= best_distance || !clear(candidate))
                    continue;
                best = candidate;
                best_distance = dx * dx + dy * dy;
            }
        }
        if (best)
            return YieldPlace{*best, false};
    }
    if (can_retreat) {
        for (const int cells : {5, 4, 3}) {
            const CPoint candidate(start.x + Float2Int(direction.x * cells), start.y + Float2Int(direction.y * cells));
            if (clear(candidate))
                return YieldPlace{candidate, true};
        }
    }
    return std::nullopt;
}

void RequestFriendlyYield(CollisionData &data, CMatrixRobotAI &other, const D3DXVECTOR2 &delta, float distance) {
    auto &requester = *data.robot;
    const bool early = distance > COLLIDE_BOT_R * 3.0f;
    if (early) {
        // Reuse the collision query. Only preempt a head-on encounter predicted
        // within half a second, never a parallel column or an idle neighbour.
        if (!Mods::switches().local_navigation || distance > COLLIDE_BOT_R * 4.f ||
            (g_MatrixMap->GetTime() / LOGIC_TAKT_PERIOD + requester.GetSimId()) % 5 != 0 ||
            data.vel.x * other.m_Velocity.x + data.vel.y * other.m_Velocity.y >= 0.f) return;
        const D3DXVECTOR2 relative(requester.m_Velocity.x - other.m_Velocity.x,
                                   requester.m_Velocity.y - other.m_Velocity.y);
        const float speed2 = D3DXVec2LengthSq(&relative);
        if (speed2 < 1e-6f) return;
        const float ticks = std::clamp(-D3DXVec2Dot(&delta, &relative) / speed2, 0.f,
                                       500.f / LOGIC_TAKT_PERIOD);
        const auto closest = delta + relative * ticks;
        if (D3DXVec2LengthSq(&closest) >= POW2(COLLIDE_BOT_R * 2.f)) return;
    }
    if (requester.FindOrderLikeThat(ROT_MOVE_RETURN) ||
        requester.IsDriven() || !requester.FindOrderLikeThat(ROT_MOVE_TO) || !other.CanBreakOrder())
        return;
    const D3DXVECTOR2 travel(data.vel.x, data.vel.y);
    if (D3DXVec2LengthSq(&travel) < 1e-8f)
        return;

    D3DXVECTOR2 direction;
    D3DXVec2Normalize(&direction, &travel);
    if (D3DXVec2Dot(&delta, &direction) >= 0 ||
        std::abs(delta.x * direction.y - delta.y * direction.x) > COLLIDE_BOT_R * 1.8f)
        return;
    CPoint requester_destination;
    if (!requester.GetMoveToCoords(requester_destination))
        return;
    const auto center = [](const CPoint &cell) {
        return D3DXVECTOR2(cell.x + ROBOT_MOVECELLS_PER_SIZE * .5f,
                           cell.y + ROBOT_MOVECELLS_PER_SIZE * .5f) * GLOBAL_SCALE_MOVE;
    };
    const auto requester_goal = center(requester_destination) - D3DXVECTOR2(other.m_PosX, other.m_PosY);
    // At an occupied destination there is no remaining lane beyond the blocker.
    // Only ask an idle ally to vacate it after sustained contact.
    const bool near_goal = data.stalled && distance < COLLIDE_BOT_R * 2.1f &&
        D3DXVec2LengthSq(&requester_goal) < POW2(COLLIDE_BOT_R * 2) &&
        (g_MatrixMap->GetTime() / LOGIC_TAKT_PERIOD + requester.GetSimId()) % 25 == 0;
    CPoint other_destination;
    if (near_goal && !g_MatrixMap->IsHumanControlled(requester.GetSide()) &&
        !requester.IsDisableManual() && !requester.GetCaptureFactory() &&
        other.FindOrderLikeThat(ROT_FIRE) && !other.FindOrderLikeThat(ROT_MOVE_TO) &&
        !other.FindOrderLikeThat(ROT_MOVE_RETURN) && !other.IsDriven() && !other.IsDisableManual() &&
        D3DXVec2LengthSq(&requester_goal) < POW2(COLLIDE_BOT_R)) {
        // Keep the gun in position. Park the arriving AI on its own side of the blocker.
        if (const auto place = FindYieldPlace(requester, other, -direction, false)) {
            requester.GetEnv()->m_Place = -1;
            requester.GetEnv()->m_PlaceAdd = place->cell;
            requester.MoveTo(place->cell.x, place->cell.y);
        }
        return;
    }
    if (near_goal && requester.GetSimId() < other.GetSimId() &&
        !g_MatrixMap->IsHumanControlled(requester.GetSide()) && !requester.GetCaptureFactory() &&
        !other.GetCaptureFactory() && !other.IsDriven() && !other.IsDisableManual() &&
        !other.FindOrderLikeThat(ROT_MOVE_RETURN) && other.GetMoveToCoords(other_destination) &&
        other_destination == requester_destination) {
        // Two AI units cannot park on the same cell. The lower ID keeps it.
        // Move only the duplicate to a verified free pocket, without reserving the shared cell again.
        if (const auto place = FindYieldPlace(other, requester, direction, false)) {
            other.GetEnv()->m_Place = -1;
            other.GetEnv()->m_PlaceAdd = place->cell;
            other.MoveTo(place->cell.x, place->cell.y);
        }
        return;
    }
    const bool occupied_goal = near_goal && !other.GetOrdersInPool() &&
        D3DXVec2LengthSq(&requester_goal) < POW2(COLLIDE_BOT_R);
    if (!occupied_goal && D3DXVec2Dot(&requester_goal, &direction) < COLLIDE_BOT_R)
        return;

    if (other.GetMoveToCoords(other_destination)) {
        if (requester.GetGroupLogic() >= 0 && requester.GetGroupLogic() == other.GetGroupLogic())
            return; // Local collision avoidance keeps the squad moving while it turns or parks.
        const D3DXVECTOR2 heading(other.m_Forward.x, other.m_Forward.y);
        if (D3DXVec2Dot(&direction, &heading) > -0.5f || requester.GetSimId() >= other.GetSimId())
            return;
        // Robots turning into adjacent destinations may face each other briefly without crossing paths.
        const auto other_goal = center(other_destination) - D3DXVECTOR2(requester.m_PosX, requester.m_PosY);
        if (D3DXVec2Dot(&other_goal, &direction) > 0)
            return;
    }
    else if (early) return;
    other.YieldToRobot(requester, direction, !early);
}

} // namespace

bool CMatrixRobotAI::YieldToRobot(const CMatrixRobotAI &requester, const D3DXVECTOR2 &direction, bool retreat) {
    if (GetMaxSpeed() <= 0 || IsDriven() || GetCaptureFactory() || IsDisableManual())
        return false;
    if (FindOrderLikeThat(ROT_MOVE_RETURN)) {
        // A second lane may cross the waiting pocket. Allow one lateral correction
        // while keeping the original destination and without stacking return orders.
        auto &pending = m_OrdersList[0];
        if (!Mods::switches().local_navigation || pending.GetOrderType() != ROT_MOVE_RETURN ||
            std::abs(pending.m_Param3) != 1.f || pending.m_Param4 <= 0 ||
            pending.m_Param4 == requester.GetSimId() || m_OrdersInPool >= MAX_ORDERS ||
            FindOrderLikeThat(ROT_MOVE_TO) || g_MatrixMap->GetTime() - m_MoveTestChange < 1800 ||
            (g_MatrixMap->GetTime() / LOGIC_TAKT_PERIOD + GetSimId()) % 25 != 0 ||
            POW2(m_PosX - requester.m_PosX) + POW2(m_PosY - requester.m_PosY) > POW2(COLLIDE_BOT_R * 2.1f))
            return false;
        const auto pocket = FindYieldPlace(*this, requester, direction, false);
        if (!pocket) return false;
        pending.m_Param3 = 3.f;
        pending.m_Param4 = requester.GetSimId();
        MoveTo(pocket->cell.x, pocket->cell.y);
        m_OrdersList[0].m_Param4 = move_after_yield;
        return true;
    }
    if (m_OrdersInPool + (FindOrderLikeThat(ROT_MOVE_TO) ? 1 : 2) > MAX_ORDERS)
        return false;
    const auto place = FindYieldPlace(*this, requester, direction, retreat);
    if (!place)
        return false;
    CPoint resume(GetMapPosX(), GetMapPosY());
    const bool interrupted = GetMoveToCoords(resume);
    auto *order = AllocPlaceForOrderOnTop();
    if (!order)
        return false;
    const float mode = !interrupted && Mods::switches().local_navigation ? 2.f : 1.f;
    order->SetOrder(ROT_MOVE_RETURN, float(resume.x), float(resume.y), place->retreat ? -mode : mode,
                    requester.GetSimId());
    MoveTo(place->cell.x, place->cell.y);
    m_OrdersList[0].m_Param4 = move_after_yield;
    return true;
}

// Displace the blocker without issuing it an order. Bias a head-on contact
// towards one side so the robots do not keep pushing along the same axis.
static void ClearBaseExit(const CollisionData &data, CMatrixRobotAI &blocker, D3DXVECTOR2 separation, float distance) {
    const float overlap = 2.f * COLLIDE_BOT_R - distance;
    if (overlap <= 0 || !blocker.IsLiveRobot() || blocker.m_CurrState != ROBOT_SUCCESSFULLY_BUILD)
        return;
    D3DXVECTOR2 forward(data.robot->m_Forward.x, data.robot->m_Forward.y);
    D3DXVec2Normalize(&forward, &forward);
    const D3DXVECTOR2 lateral(-forward.y, forward.x);
    const float side = D3DXVec2Dot(&separation, &lateral) < 0 ? -1.f : 1.f;
    const float step = std::min(overlap, std::max(1.f, D3DXVec3Length(&data.vel) * 2.f));
    const auto normal = distance > .001f ? separation / distance : forward;
    const auto push = (normal + lateral * side) * step;
    D3DXVECTOR3 delta(push.x, push.y, 0);
    const auto wall = blocker.SphereRobotToAABBObstacleCollision(delta, D3DXVECTOR3(0, 0, 0));
    // The lift itself can lie outside the move grid. Never snap a blocker
    // across a wall when the obstacle solver tries to eject it from there.
    if (D3DXVec3LengthSq(&wall) > D3DXVec3LengthSq(&delta))
        return;
    blocker.m_PosX += delta.x + wall.x;
    blocker.m_PosY += delta.y + wall.y;
    blocker.MapPosCalc();
    blocker.RChange(MR_Matrix | MR_ShadowProjGeom | MR_ShadowProjTex | MR_ShadowStencil);
}

static bool CollisionCallback(
    [[maybe_unused]] const D3DXVECTOR3 &fpos,
    CMatrixMapStatic *pObject,
    uintptr_t user)
{
    CollisionData *data = (CollisionData *)user;

    const int tm = 2;

    if (pObject->IsRobot() && !pObject->AsRobot()->IsAutomaticMode()) {
        CMatrixRobotAI *pCurrBot = pObject->AsRobot();
        D3DXVECTOR2 my_pos =
                D3DXVECTOR2(data->robot->m_PosX, data->robot->m_PosY) + D3DXVECTOR2(data->vel.x, data->vel.y);
        D3DXVECTOR2 collide_pos = D3DXVECTOR2(
                pCurrBot->m_PosX, pCurrBot->m_PosY) /*+ D3DXVECTOR2(pCurrBot->m_Velocity.x, pCurrBot->m_Velocity.y)*/;
        D3DXVECTOR2 vDist = my_pos - collide_pos;
        float dist = D3DXVec2Length(&vDist) /*D3DXVec2LengthSq(&vDist)*/;
        const bool friendly = data->robot->GetSide() == pCurrBot->GetSide();
        if (Mods::switches().path_recovery && data->robot->m_CurrState == ROBOT_BASE_MOVEOUT &&
            data->robot->GetBase()) {
            ClearBaseExit(*data, *pCurrBot, -vDist, dist);
            return true;
        }
        const bool friendly_yield = Mods::switches().friendly_yield && friendly;
        if (friendly_yield)
            RequestFriendlyYield(*data, *pCurrBot, vDist, dist);

        if (dist < (COLLIDE_BOT_R + COLLIDE_BOT_R) /**(COLLIDE_BOT_R + COLLIDE_BOT_R)*/) {
            while (true) {
                float vd = POW2(data->vel.x) + POW2(data->vel.y);
                if (fabs(vd) < POW2(0.0001f))
                    break;

                float d = 1.0f / (float)sqrt(vd);
                float vx = data->vel.x * d;
                float vy = data->vel.y * d;

                data->robot->IncColsWeight(data->ms * tm);
                data->robot->IncColsWeight2(data->ms * tm);
                pCurrBot->IncColsWeight(data->ms * tm);
                pCurrBot->IncColsWeight2(data->ms * tm);
                if (data->robot->GetColsWeight2() > 500 * tm)
                    data->robot->SetColsWeight2(500 * tm);

                if (!pCurrBot->IsAutomaticMode()) {
                    if (data->robot->GetColsWeight2() < 200 * tm) {  // Если недавно столкнулись
                        float vd2 = POW2(pCurrBot->m_Velocity.x) + POW2(pCurrBot->m_Velocity.y);
                        if (vd2 > POW2(0.0001f)) {                      // Если робот движется
                            if ((vx * -vDist.x + vy * -vDist.y) > 0) {  // И он находится впереди
                                if (vx * pCurrBot->m_Velocity.x + vy * pCurrBot->m_Velocity.y >
                                    0) {  // И движется приблезительно в одну сторону

                                    if ((pCurrBot->m_Velocity.x * vDist.x + pCurrBot->m_Velocity.y * vDist.y) > 0 &&
                                        pCurrBot->CollisionId() < data->robot->CollisionId())
                                        ;  // Только один из двух роботов моежт двигатся
                                    else {
                                        data->stop = true;
                                        data->far_col = true;
                                        data->robot->m_ColSpeed =
                                                std::min(data->robot->m_GroupSpeed, pCurrBot->m_GroupSpeed * 0.5f);
                                    }
                                }
                            }
                        }
                    }
                }

#ifdef _SUB_BUG
                g_MatrixMap->m_DI.T(
                        L"ColsWeight",
                        std::wstring().Format(L"<i>    <i>", data->robot->GetColsWeight(), data->robot->GetColsWeight2())
                                .Get(),
                        1000);
#endif

                if (friendly_yield || data->robot->GetColsWeight() < 500 * tm)
                    break;
                data->robot->SetColsWeight(500 * tm);

                d = 1.0f / dist;
                float dx = -vDist.x * d, dy = -vDist.y * d;

                if (!((vx * dx + vy * dy) > cos(90 * ToRad)))
                    break;

                d = POW2(pCurrBot->m_Velocity.x) + POW2(pCurrBot->m_Velocity.y);
                if (d > 0) {
                    d = 1.0f / (float)sqrt(d);
                    float dvx = pCurrBot->m_Velocity.x * d;
                    float dvy = pCurrBot->m_Velocity.y * d;

                    if (!((vx * dvx + vy * dvy) < -cos(45 * ToRad))) {
                        data->robot->SetColsWeight(0);
                        break;
                    }
                }

                if (!data->robot->FindOrderLikeThat(ROT_MOVE_RETURN) && data->robot->m_Side == pCurrBot->m_Side) {
                    if (!pCurrBot->IsAutomaticMode()) {
                        if (!pCurrBot->FindOrderLikeThat(ROT_MOVE_RETURN)) {
                            CPoint tp;
                            if (pCurrBot->GetMoveToCoords(tp))
                                pCurrBot->MoveReturn(tp.x, tp.y);
                            else
                                pCurrBot->MoveReturn(pCurrBot->GetMapPosX(), pCurrBot->GetMapPosY());
                        }

                        int tpx = pCurrBot->GetMapPosX();
                        int tpy = pCurrBot->GetMapPosY();
                        if (g_MatrixMap->PlaceFindNearReturn(pCurrBot->m_Unit[0].u1.s1.m_Kind - 1, 4, tpx, tpy, pCurrBot)) {
                            pCurrBot->MoveTo(tpx, tpy);
                            pCurrBot->GetEnv()->AddBadCoord(CPoint(tpx, tpy));
                        }
                    }
                }
                data->robot->SetColsWeight(0);

                break;
            }

            /*            if(data->robot->m_CurrState == ROBOT_BASE_MOVEOUT ||
               data->robot->FindOrderLikeThat(ROT_MOVE_TO, ROT_GETING_LOST)){ pCurrBot->GetLost(data->robot->m_Forward);
                            float vel_len1 = D3DXVec3LengthSq(&pCurrBot->m_Velocity);
                            float vel_len2 = D3DXVec3LengthSq(&data->robot->m_Velocity);

                            if(vel_len1 > ZERO_VELOCITY*ZERO_VELOCITY && vel_len1 < vel_len2){
                                D3DXVec3Normalize(&data->robot->m_Velocity, &data->robot->m_Velocity);
                                data->robot->m_Velocity *= (float)sqrt(vel_len1);
                            }

                        }*/
            float correction = float(COLLIDE_BOT_R + COLLIDE_BOT_R - /*sqrt*/ (dist)) * 0.5f;
            D3DXVec2Normalize(&vDist, &vDist);
            vDist *= correction;
            data->result += D3DXVECTOR3(vDist.x, vDist.y, 0);
            data->robot->IncCols();
        }
        else if (dist < (COLLIDE_BOT_R * 4.0f) /**(COLLIDE_BOT_R + COLLIDE_BOT_R)*/) {
            while (true) {
                float vd = POW2(data->vel.x) + POW2(data->vel.y);
                if (fabs(vd) < POW2(0.0001f))
                    break;

                float d = 1.0f / (float)sqrt(vd);
                float vx = data->vel.x * d;
                float vy = data->vel.y * d;

                if (friendly && (friendly_yield || Mods::switches().formations) &&
                    std::abs(vx * vDist.y - vy * vDist.x) >= COLLIDE_BOT_R * 2)
                    break;

                if (!pCurrBot->IsAutomaticMode()) {
                    float vd2 = POW2(pCurrBot->m_Velocity.x) + POW2(pCurrBot->m_Velocity.y);
                    if (vd2 > POW2(0.0001f)) {                      // Если робот движется
                        if ((vx * -vDist.x + vy * -vDist.y) > 0) {  // И он находится впереди
                            if (vx * pCurrBot->m_Velocity.x + vy * pCurrBot->m_Velocity.y >
                                0) {  // И движется приблезительно в одну сторону

                                if ((pCurrBot->m_Velocity.x * vDist.x + pCurrBot->m_Velocity.y * vDist.y) > 0 &&
                                    pCurrBot->CollisionId() < data->robot->CollisionId())
                                    ;  // Только один из двух роботов моежт двигатся
                                else {
                                    // Formation members keep their own speed up to physical contact.
                                    if (friendly && Mods::switches().formations && data->robot->GetGroupLogic() >= 0 &&
                                        data->robot->GetGroupLogic() == pCurrBot->GetGroupLogic() &&
                                        g_MatrixMap->GetSideById(pCurrBot->GetSide())->FormationState().Active(pCurrBot->GetGroupLogic()))
                                        break;
                                    data->far_col = true;
                                    data->robot->m_ColSpeed = std::min(data->robot->m_GroupSpeed, pCurrBot->m_GroupSpeed * .5f);
                                }
                            }
                        }
                    }
                }
                break;
            }
        }
    }
    else if (pObject->GetObjectType() == OBJECT_TYPE_CANNON) {
        CMatrixCannon *cannon = ((CMatrixCannon *)pObject);
        D3DXVECTOR2 my_pos =
                D3DXVECTOR2(data->robot->m_PosX, data->robot->m_PosY) + D3DXVECTOR2(data->vel.x, data->vel.y);
        D3DXVECTOR2 collide_pos = cannon->m_Pos;
        D3DXVECTOR2 vDist = my_pos - collide_pos;
        float dist = D3DXVec2Length(&vDist) /*D3DXVec2LengthSq(&vDist)*/;
        //#ifdef _SUB_BUG
        //                CHelper::Create(1,1)->Cone(D3DXVECTOR3(cannon->m_Pos.x, cannon->m_Pos.y, 5.9f),
        //                D3DXVECTOR3(cannon->m_Pos.x, cannon->m_Pos.y, 7),  CANNON_COLLIDE_R,  CANNON_COLLIDE_R,
        //                0xffffffff, 0xffffffff,  12); g_MatrixMap->m_DI.T(L"CAN_DIST", std::wstring(dist));
        //#endif

        if (dist < (COLLIDE_BOT_R + CANNON_COLLIDE_R) /**(COLLIDE_BOT_R + CANNON_COLLIDE_R)*/) {
            float correction = float(COLLIDE_BOT_R + CANNON_COLLIDE_R - /*sqrt*/ (dist));
            //#ifdef _SUB_BUG
            //                    g_MatrixMap->m_DI.T(L"correction", std::wstring(correction));
            //#endif
            D3DXVec2Normalize(&vDist, &vDist);
            vDist *= correction;
            data->result += D3DXVECTOR3(vDist.x, vDist.y, 0);
            data->robot->IncCols();
        }
    }
    return true;
}

D3DXVECTOR3 CMatrixRobotAI::RobotToObjectCollision(const D3DXVECTOR3 &vel, int ms) {
    SimProfile::Scope profile(SimProfile::Collision);
    CollisionData data;
    data.result = D3DXVECTOR3(0, 0, 0);
    data.robot = this;
    data.vel = vel;
    data.stop = false;
    data.ms = ms;
    data.far_col = false;
    data.stalled = Mods::switches().local_navigation && g_MatrixMap->GetTime() - m_MoveTestChange >= 500;
    g_MatrixMap->FindObjects(D3DXVECTOR3(m_PosX, m_PosY, m_Core->m_GeoCenter.z), COLLIDE_BOT_R * 3, 1,
                             TRACE_ROBOT | TRACE_CANNON, this, CollisionCallback, (uintptr_t)&data);

    if (!data.far_col)
        m_ColSpeed = 100.0f;

    if (data.stop)
        return -vel;
    else
        return data.result;
}

void CMatrixRobotAI::WallAvoid(const D3DXVECTOR3 &o, const D3DXVECTOR3 &dest) {
    m_CollAvoid = D3DXVECTOR3(0, 0, 0);
    return;
    if (o.x != 0 || o.y != 0) {
        D3DXVECTOR3 true_forward(1, 0, 0);
        float sign1 = m_Forward.x * true_forward.x + m_Forward.y * true_forward.y;
        true_forward = D3DXVECTOR3(0, 1, 0);
        float sign2 = m_Forward.x * true_forward.x + m_Forward.y * true_forward.y;
        // HelperCreate(1, 0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 30), D3DXVECTOR3(m_PosX, m_PosY, 0) +
        // D3DXVECTOR3(true_forward.x * 100, true_forward.y * 100, 30), 0xff00ff00, 0xff00ff00); HelperCreate(1,
        // 0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50), D3DXVECTOR3(m_PosX, m_PosY, 0) + D3DXVECTOR3(m_Forward.x * 100,
        // m_Forward.y * 100, 50), 0xffffff00, 0xffffff00); if(sign < 0)
        //    CDText::T("SIGN", "<<<<");
        // else
        //    CDText::T("SIGN", ">>>>");

        if (o.x != 0 && o.y != 0) {
            D3DXVECTOR3 o_norm(0, 0, 0);
            D3DXVec3Normalize(&o_norm, &o);

            float cos1 = m_Forward.x * o_norm.x;
            float angle1 = (float)acos(cos1);

            float cos2 = m_Forward.y * o_norm.y;
            float angle2 = (float)acos(cos2);

            if (fabs(angle1) > GRAD2RAD(120)) {
                // we are perp to Y
                if (o.y < 0)
                    m_CollAvoid = D3DXVECTOR3(0, -1, 0);
                else
                    m_CollAvoid = D3DXVECTOR3(0, 1, 0);
            }
            else if (fabs(angle2) > GRAD2RAD(120)) {
                // we are perp to X
                if (o.x < 0)
                    m_CollAvoid = D3DXVECTOR3(-1, 0, 0);
                else
                    m_CollAvoid = D3DXVECTOR3(1, 0, 0);
            }
        }
        else if (o.x != 0 /* || ((o.x != 0 && o.y != 0) && fabs(o.x) > fabs(o.y))*/) {
            //это условие избыточно, оно зарезервировано для возможных изменений

            if (o.x > 0) {
                if (sign2 < 0) {
                    m_CollAvoid += D3DXVECTOR3(0, -1, 0);
                }
                else {
                    m_CollAvoid += D3DXVECTOR3(0, 1, 0);
                }
            }
            else {
                if (sign2 < 0) {
                    m_CollAvoid += D3DXVECTOR3(0, -1, 0);
                }
                else {
                    m_CollAvoid += D3DXVECTOR3(0, 1, 0);
                }
            }
        }
        else if (o.y != 0 /* || ((o.x != 0 && o.y != 0) && fabs(o.y) > fabs(o.x))*/) {
            //это условие избыточно, оно зарезервировано для возможных изменений
            if (o.y > 0) {
                if (sign1 < 0) {
                    m_CollAvoid += D3DXVECTOR3(-1, 0, 0);
                }
                else {
                    m_CollAvoid += D3DXVECTOR3(1, 0, 0);
                }
            }
            else {
                if (sign1 < 0) {
                    m_CollAvoid += D3DXVECTOR3(-1, 0, 0);
                }
                else {
                    m_CollAvoid += D3DXVECTOR3(1, 0, 0);
                }
            }
        }
    }

    if (m_CollAvoid.x || m_CollAvoid.y) {
        D3DXVECTOR3 dest_n = dest - D3DXVECTOR3(m_PosX, m_PosY, 0);
        D3DXVec3Normalize(&dest_n, &dest_n);

        float cos = dest_n.x * m_CollAvoid.x + dest_n.y * m_CollAvoid.y;
        float angle = (float)acos(cos);

        if (const CMatrixSideUnit *driver = Driver())
        {
            if (driver->DriveKeys(Pilot()) & (Commands::DRIVE_LEFT | Commands::DRIVE_RIGHT))
            {
                ZeroMemory(&m_CollAvoid, sizeof(D3DXVECTOR3));
            }
        }

        if (angle >= GRAD2RAD(90)) {
            ZeroMemory(&m_CollAvoid, sizeof(D3DXVECTOR3));
        }
    }
}

D3DXVECTOR3 CMatrixRobotAI::SphereToAABB(const D3DXVECTOR2 &pos, const SMatrixMapMove *smm, const CPoint &cell,
                                         BYTE corner)  //, bool revers_x, bool revers_y)
{
    // byte corner = smm->GetType(m_Unit[0].u1.s1.m_Kind-1);

    // if (corner != 0xff)
    //{

    float dcol = 0, dsx = 0, dsy = 0;

    D3DXVECTOR2 lu(cell.x * GLOBAL_SCALE_MOVE, cell.y * GLOBAL_SCALE_MOVE);
    D3DXVECTOR2 rd(lu.x + GLOBAL_SCALE_MOVE, lu.y + GLOBAL_SCALE_MOVE);

    if (SphereToAABBCheck(pos, lu, rd, dcol, dsx, dsy)) {
        //        #ifdef _SUB_BUG
        //        CHelper::Create(1,1)->Cone(D3DXVECTOR3(pos.x, pos.y, 0.9f), D3DXVECTOR3(pos.x, pos.y, 3.0f),
        //        COLLIDE_BOT_R,  COLLIDE_BOT_R, 0xffffffff, 0xffffffff,  12);
        ////line1(-)top
        //        CHelper::Create(1,0)->Line(D3DXVECTOR3(vLu.x, vLu.y, 1),
        //						D3DXVECTOR3(vRu.x, vRu.y, 1),
        //						0xffff0000,0xffff0000);
        //
        ////line2(|)left
        //        CHelper::Create(1,0)->Line(D3DXVECTOR3(vLu.x, vLu.y, 1),
        //						D3DXVECTOR3(vLd.x, vLd.y, 1),
        //						0xffff0000,0xffff0000);
        //
        ////line3(|)right
        //        CHelper::Create(1,0)->Line(D3DXVECTOR3(vRu.x, vRu.y, 1),
        //						D3DXVECTOR3(vRd.x, vRd.y, 1),
        //						0xffff0000,0xffff0000);
        ////line4(-)bottom
        //        CHelper::Create(1,0)->Line(D3DXVECTOR3(vLd.x, vLd.y, 1),
        //						D3DXVECTOR3(vRd.x, vRd.y, 1),
        //						0xffff0000,0xffff0000);
        //        #endif

        // place for spherical and triangle corners
        if (corner > 0) {
            //#ifdef _SUB_BUG
            // CHelper::Create(1,1)->Cone(D3DXVECTOR3(vLu.x+COLLIDE_SPHERE_R, vLu.y+COLLIDE_SPHERE_R, 1),
            // D3DXVECTOR3(vLu.x+COLLIDE_SPHERE_R, vLu.y+COLLIDE_SPHERE_R, 2),  COLLIDE_SPHERE_R,  COLLIDE_SPHERE_R,
            // 0xffffffff, 0xffffffff,  12); #endif check for spherical corner or zubchik

            // byte c1 = (corner & 1);
            // byte c2 = (corner & 2);
            // byte c4 = (corner & 4);
            // byte c8 = (corner & 8);

            // byte z1 = (corner & 16);
            // byte z2 = (corner & 32);
            // byte z4 = (corner & 64);
            // byte z8 = (corner & 128);

            byte cr = 0, zb = 0;

            if (pos.x > lu.x + GLOBAL_SCALE_MOVE * 0.5f) {
                if (pos.y < lu.y + GLOBAL_SCALE_MOVE * 0.5f) {
                    // 1
                    if (corner & 16)
                        zb = (corner & 16);
                    else
                        cr = (corner & 1);
                }
                else {
                    // 2
                    if (corner & 32)
                        zb = (corner & 32);
                    else
                        cr = (corner & 2);
                }
            }
            else {
                if (pos.y < lu.y + GLOBAL_SCALE_MOVE * 0.5f) {
                    // 8
                    if (corner & 128)
                        zb = (corner & 128);
                    else
                        cr = (corner & 8);
                }
                else {
                    // 4
                    if (corner & 64)
                        zb = (corner & 64);
                    else
                        cr = (corner & 4);
                }
            }

            if (zb) {
                if ((corner & 16) || (corner & 64)) {
                    D3DXVECTOR3 v = D3DXVECTOR3(pos.x, pos.y, 0) - D3DXVECTOR3(lu.x, lu.y, 0);
                    D3DXVECTOR3 v2 = D3DXVECTOR3(GLOBAL_SCALE_MOVE, GLOBAL_SCALE_MOVE, 0);
                    D3DXVECTOR3 proj = Vec3Projection(v2, v);
                    D3DXVECTOR2 point = lu + D3DXVECTOR2(proj.x, proj.y);

                    D3DXVECTOR2 res = pos - point;
                    float res_len = D3DXVec2Length(&res);

                    if ((point.x >= lu.x && point.x <= rd.x && point.y >= lu.y && point.y <= rd.y) &&
                        res_len < COLLIDE_BOT_R) {
                        //      #ifdef _SUB_BUG
                        //      CHelper::Create(1,0)->Line(D3DXVECTOR3(vLu.x, vLu.y, 1),
                        // D3DXVECTOR3(vRd.x, vRd.y, 1),
                        // 0xffff0000,0xffff0000);
                        //      #endif

                        float cor = COLLIDE_BOT_R - res_len;
                        D3DXVec2Normalize(&res, &res);
                        res *= cor;
                        return D3DXVECTOR3(res.x, res.y, -1);
                    }
                }
                else if ((corner & 32) || (corner & 128)) {
                    D3DXVECTOR3 v = D3DXVECTOR3(pos.x, pos.y, 0) - D3DXVECTOR3(rd.x, lu.y, 0);
                    // D3DXVECTOR3 v2 = D3DXVECTOR3(vLd.x, vLd.y, 0) - D3DXVECTOR3(vRu.x, vRu.y, 0);
                    D3DXVECTOR3 v2 = D3DXVECTOR3(-GLOBAL_SCALE_MOVE, GLOBAL_SCALE_MOVE, 0);

                    D3DXVECTOR3 proj = Vec3Projection(v2, v);
                    D3DXVECTOR2 point(rd.x + proj.x, lu.y + proj.y);  //= vRu + D3DXVECTOR2(proj.x, );

                    D3DXVECTOR2 res = pos - point;
                    float res_len = D3DXVec2Length(&res);

                    // if((point.x >= vLd.x && point.x <= vRu.x && point.y >= vRu.y && point.y <= vLd.y) && res_len <
                    // COLLIDE_BOT_R){
                    if ((point.x >= lu.x && point.x <= rd.x && point.y >= lu.y && point.y <= rd.y) &&
                        res_len < COLLIDE_BOT_R) {
                        //      #ifdef _SUB_BUG
                        //      CHelper::Create(1,0)->Line(D3DXVECTOR3(vRu.x, vRu.y, 1),
                        // D3DXVECTOR3(vLd.x, vLd.y, 1),
                        // 0xffff0000,0xffff0000);
                        //      #endif
                        float cor = COLLIDE_BOT_R - res_len;
                        D3DXVec2Normalize(&res, &res);
                        res *= cor;

                        return D3DXVECTOR3(res.x, res.y, -1);
                    }
                }
                return D3DXVECTOR3(0, 0, 0);
            }
            else if (cr) {
                D3DXVECTOR3 vDist = D3DXVECTOR3(pos.x, pos.y, 0) -
                                    D3DXVECTOR3(lu.x + GLOBAL_SCALE_MOVE * 0.5f, lu.y + GLOBAL_SCALE_MOVE * 0.5f, 0);
                float dist = D3DXVec3Length /*Sq*/ (&vDist);
                if (dist < (COLLIDE_BOT_R + COLLIDE_SPHERE_R) /**(COLLIDE_BOT_R + COLLIDE_SPHERE_R)*/) {
                    float correction = float(COLLIDE_BOT_R + COLLIDE_SPHERE_R - /*sqrt*/ (dist));
                    D3DXVec3Normalize(&vDist, &vDist);
                    vDist *= correction;
                    return vDist;
                }
                return D3DXVECTOR3(0, 0, 0);
            }

            if (corner > 15)
                return D3DXVECTOR3(0, 0, 0);
        }

        //

        D3DXVECTOR2 mind_corner = lu;
        auto tmp1 = pos - lu;
        float prev_min_dist = D3DXVec2LengthSq(&tmp1);
        int angle = 8;

        auto tmp2 = pos - D3DXVECTOR2(rd.x, lu.y);
        float a = D3DXVec2LengthSq(&tmp2);
        if (a < prev_min_dist) {
            prev_min_dist = a;
            mind_corner = D3DXVECTOR2(rd.x, lu.y);
            angle = 1;
        }

        auto tmp3 = pos - rd;
        a = D3DXVec2LengthSq(&tmp3);
        if (a < prev_min_dist) {
            prev_min_dist = a;
            mind_corner = rd;
            angle = 2;
        }

        auto tmp4 = pos - D3DXVECTOR2(lu.x, rd.y);
        a = D3DXVec2LengthSq(&tmp4);

        if (a < prev_min_dist) {
            prev_min_dist = a;
            mind_corner = D3DXVECTOR2(lu.x, rd.y);
            angle = 4;
        }

        bool _GOTCHA_ = false;
        if (angle == 1) {
            // r
            // u
            BYTE a1 = 255;
            BYTE a2 = 255;
            if (cell.x < (g_MatrixMap->m_SizeMove.x - 1))
                a1 = (smm + 1)->GetType(m_Unit[0].u1.s1.m_Kind - 1);
            if (cell.y > 0)
                a2 = (smm - g_MatrixMap->m_SizeMove.x)->GetType(m_Unit[0].u1.s1.m_Kind - 1);

            // byte a1 = g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x+GLOBAL_SCALE_MOVE) /
            // int(GLOBAL_SCALE_MOVE), int(vLu.y) / int(GLOBAL_SCALE_MOVE)); byte a2 =
            // g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x) / int(GLOBAL_SCALE_MOVE),
            // int(vLu.y-GLOBAL_SCALE_MOVE) / int(GLOBAL_SCALE_MOVE));

            if ((a1 > 15 && a1 != 255) && (a2 > 15 && a2 != 255)) {
                return D3DXVECTOR3(0, 0, 0);
            }
            else if ((a1 > 15 && a1 != 255) || (a2 > 15 && a2 != 255)) {
                _GOTCHA_ = true;
            }
        }
        else if (angle == 2) {
            // r
            // d
            BYTE a1 = 255;
            BYTE a2 = 255;
            if (cell.x < (g_MatrixMap->m_SizeMove.x - 1))
                a1 = (smm + 1)->GetType(m_Unit[0].u1.s1.m_Kind - 1);
            if (cell.y < (g_MatrixMap->m_SizeMove.y - 1))
                a2 = (smm + g_MatrixMap->m_SizeMove.x)->GetType(m_Unit[0].u1.s1.m_Kind - 1);

            // byte a1 = g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x+GLOBAL_SCALE_MOVE) /
            // int(GLOBAL_SCALE_MOVE), int(vLu.y) / int(GLOBAL_SCALE_MOVE)); byte a2 =
            // g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x) / int(GLOBAL_SCALE_MOVE),
            // int(vLu.y+GLOBAL_SCALE_MOVE) / int(GLOBAL_SCALE_MOVE));

            if ((a1 > 15 && a1 != 255) && (a2 > 15 && a2 != 255)) {
                return D3DXVECTOR3(0, 0, 0);
            }
            else if ((a1 > 15 && a1 != 255) || (a2 > 15 && a2 != 255)) {
                _GOTCHA_ = true;
            }
        }
        else if (angle == 4) {
            // l
            // d
            BYTE a1 = 255;
            BYTE a2 = 255;
            if (cell.x > 0)
                a1 = (smm - 1)->GetType(m_Unit[0].u1.s1.m_Kind - 1);
            if (cell.y < (g_MatrixMap->m_SizeMove.y - 1))
                a2 = (smm + g_MatrixMap->m_SizeMove.x)->GetType(m_Unit[0].u1.s1.m_Kind - 1);

            // byte a1 = g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x-GLOBAL_SCALE_MOVE) /
            // int(GLOBAL_SCALE_MOVE), int(vLu.y) / int(GLOBAL_SCALE_MOVE)); byte a2 =
            // g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x) / int(GLOBAL_SCALE_MOVE),
            // int(vLu.y+GLOBAL_SCALE_MOVE) / int(GLOBAL_SCALE_MOVE));

            if ((a1 > 15 && a1 != 255) && (a2 > 15 && a2 != 255)) {
                return D3DXVECTOR3(0, 0, 0);
            }
            else if ((a1 > 15 && a1 != 255) || (a2 > 15 && a2 != 255)) {
                _GOTCHA_ = true;
            }
        }
        else if (angle == 8) {
            // l
            // u
            BYTE a1 = 255;
            BYTE a2 = 255;
            if (cell.x > 0)
                a1 = (smm - 1)->GetType(m_Unit[0].u1.s1.m_Kind - 1);
            if (cell.y > 0)
                a2 = (smm - g_MatrixMap->m_SizeMove.x)->GetType(m_Unit[0].u1.s1.m_Kind - 1);

            // byte a1 = g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x-GLOBAL_SCALE_MOVE) /
            // int(GLOBAL_SCALE_MOVE), int(vLu.y) / int(GLOBAL_SCALE_MOVE)); byte a2 =
            // g_MatrixMap->GetCellMoveType(m_Unit[0].u1.s1.m_Kind-1, int(vLu.x) / int(GLOBAL_SCALE_MOVE),
            // int(vLu.y-GLOBAL_SCALE_MOVE) / int(GLOBAL_SCALE_MOVE));

            if ((a1 > 15 && a1 != 255) && (a2 > 15 && a2 != 255)) {
                return D3DXVECTOR3(0, 0, 0);
            }
            else if ((a1 > 15 && a1 != 255) || (a2 > 15 && a2 != 255)) {
                _GOTCHA_ = true;
            }
        }

        float dx = pos.x - mind_corner.x;
        dx *= dx;

        float dy = pos.y - mind_corner.y;
        dy *= dy;

        D3DXVECTOR3 result(0, 0, 0), result2(0, 0, 0);

        if (dx > dy) {
            result = D3DXVECTOR3(pos.x, 0, 0) - D3DXVECTOR3(mind_corner.x, 0, 0);
            result2 = D3DXVECTOR3(pos.x, pos.y, 0) - D3DXVECTOR3(mind_corner.x, mind_corner.y, 0);
            D3DXVECTOR3 gotcha;
            D3DXVec3Normalize(&gotcha, &result2);

            float cos1 = gotcha.x * 1 + gotcha.y * 0;
            float cos2 = gotcha.x * 0 + gotcha.y * 1;
            if (_GOTCHA_) {
                if (angle == 1 && (cos1 > 0 && cos2 < 0)) {
                    result = result2;
                }
                else if (angle == 2 && (cos1 > 0 && cos2 > 0)) {
                    result = result2;
                }
                else if (angle == 4 && (cos1 < 0 && cos2 > 0)) {
                    result = result2;
                }
                else if (angle == 8 && (cos1 < 0 && cos2 < 0)) {
                    result = result2;
                }
            }
            D3DXVec3Normalize(&result, &result);
            result *= COLLIDE_BOT_R - (float)sqrt(dcol);
        }
        else if (dx < dy) {
            result = D3DXVECTOR3(0, pos.y, 0) - D3DXVECTOR3(0, mind_corner.y, 0);
            result2 = D3DXVECTOR3(pos.x, pos.y, 0) - D3DXVECTOR3(mind_corner.x, mind_corner.y, 0);
            D3DXVECTOR3 gotcha;
            D3DXVec3Normalize(&gotcha, &result2);
            float cos1 = gotcha.x * 1 + gotcha.y * 0;
            float cos2 = gotcha.x * 0 + gotcha.y * 1;

            if (_GOTCHA_) {
                if (angle == 1 && (cos1 > 0 && cos2 < 0)) {
                    result = result2;
                }
                else if (angle == 2 && (cos1 > 0 && cos2 > 0)) {
                    result = result2;
                }
                else if (angle == 4 && (cos1 < 0 && cos2 > 0)) {
                    result = result2;
                }
                else if (angle == 8 && (cos1 < 0 && cos2 < 0)) {
                    result = result2;
                }
            }
            D3DXVec3Normalize(&result, &result);
            result *= COLLIDE_BOT_R - (float)sqrt(dcol);
        }

        return result;
    }
    //}
    return D3DXVECTOR3(0, 0, 0);
}

bool CMatrixRobotAI::SphereToAABBCheck(const D3DXVECTOR2 &p, const D3DXVECTOR2 &vMin, const D3DXVECTOR2 &vMax, float &d,
                                       float &dsx, float &dsy) {
    float distance = 0;

    if (p.x < vMin.x) {
        float dx = p.x - vMin.x;
        distance += dx * dx;
        dsx += dx * dx;
    }
    else if (p.x > vMax.x) {
        float dx = p.x - vMax.x;
        distance += dx * dx;
        dsx += dx * dx;
    }

    if (p.y < vMin.y) {
        float dy = p.y - vMin.y;
        distance += dy * dy;
        dsy += dy * dy;
    }
    else if (p.y > vMax.y) {
        float dy = p.y - vMax.y;
        distance += dy * dy;
        dsy += dy * dy;
    }

    d = distance;
    return distance <= (COLLIDE_BOT_R * COLLIDE_BOT_R);
}
// void CMatrixRobotAI::OBBToAABBCollision(int nHeight, int nWidth)
//{
//
//	D3DXVECTOR2 curBlock, checkingBlock, point_tmp, s_field(0,0), s_me(0,0);
//	D3DXVECTOR2 botDirFN(m_Unit[0].m_Matrix._21, m_Unit[0].m_Matrix._22),
//		botDirUN(m_Unit[0].m_Matrix._11, m_Unit[0].m_Matrix._12),
//		botDirBN, botDirDN, worldDirFN(0, 1), worldDirUN(1, 0), worldDirBN(0, -1),worldDirDN(-1, 0);
//
//	D3DXVec2Normalize(&botDirFN, &botDirFN);
//	D3DXVec2Normalize(&botDirUN, &botDirUN);
//
//	botDirBN = botDirFN * (-1);
//	botDirDN = botDirUN * (-1);
//
//	D3DXVECTOR2 future_pos;
//	D3DXVECTOR2 vLu;
//	D3DXVECTOR2 vRu;
//	D3DXVECTOR2 vLd;
//	D3DXVECTOR2 vRd;
//
//	D3DXVECTOR3 Velocity(m_Velocity);
//
//	for(int nE = 1; nE <= 1; nE++){
//		D3DXVECTOR3 vRight(0, 0, 0), vRightPrev(0,0, 0);
//		D3DXVECTOR3 vLeft(0, 0, 0), vLeftPrev(0, 0, 0);
//		D3DXVECTOR3 vForward(0, 0, 0), vForwardPrev(0, 0, 0);
//		D3DXVECTOR3 vBackward(0, 0, 0), vBackwardPrev(0, 0, 0);
//		D3DXVECTOR3 vLuCor(0, 0, 0), vLuCorPrev(0, 0, 0);
//		D3DXVECTOR3 vRuCor(0, 0, 0), vRuCorPrev(0, 0, 0);
//		D3DXVECTOR3 vLdCor(0, 0, 0), vLdCorPrev(0, 0, 0);
//		D3DXVECTOR3 vRdCor(0, 0, 0), vRdCorPrev(0, 0, 0);
//
//		future_pos = D3DXVECTOR2(m_PosX, m_PosY) + D3DXVECTOR2(Velocity.x, Velocity.y);
//		s_me = future_pos + ((botDirFN * (float)(nHeight * int(GLOBAL_SCALE)) / 2) + (botDirUN * (float)(nWidth *
//int(GLOBAL_SCALE)) / 2));
//
//		s_field.y = float( (int(future_pos.y) / int(GLOBAL_SCALE)) - COLLIDE_FIELD_R);
//		s_field.x = float( (int(future_pos.x) / int(GLOBAL_SCALE)) - COLLIDE_FIELD_R);
//
//		vLu = s_me;
//		vRu = s_me + botDirDN * (float)(nWidth * int(GLOBAL_SCALE));
//		vLd = s_me + botDirBN * (float)(nHeight * int(GLOBAL_SCALE));
//		vRd = s_me + botDirBN * (float)(nHeight * int(GLOBAL_SCALE)) + botDirDN * (float)(nWidth * int(GLOBAL_SCALE));
//
//
///*
//		for(int i = 0; i < 7; i++) {
//			D3DXVECTOR3 v1=D3DXVECTOR3(s_field.x*GLOBAL_SCALE,s_field.y*GLOBAL_SCALE+GLOBAL_SCALE*i,1);
//			D3DXVECTOR3 v2=D3DXVECTOR3(s_field.x*GLOBAL_SCALE+GLOBAL_SCALE*7,s_field.y*GLOBAL_SCALE+GLOBAL_SCALE*i,1);
//
//			CHelper::Create(1,0)->Line(v1,v2,0xffff0000,0xffff0000);
//
//			v1=D3DXVECTOR3(s_field.x*GLOBAL_SCALE+GLOBAL_SCALE*i,s_field.y*GLOBAL_SCALE,1);
//			v2=D3DXVECTOR3(s_field.x*GLOBAL_SCALE+GLOBAL_SCALE*i,s_field.y*GLOBAL_SCALE+GLOBAL_SCALE*7,1);
//
//			CHelper::Create(1,0)->Line(v1,v2,0xffff0000,0xffff0000);
//		}
//*/
//		for(int outerLoop = 0; outerLoop <= 6; outerLoop++){
//			checkingBlock.y = (s_field.y + outerLoop);
//			for(int innerLoop = 0; innerLoop <= 6; innerLoop++){
//				checkingBlock.x = (s_field.x + innerLoop);
//
//				D3DXVECTOR2 vCellLu, vCellRu, vCellLd, vCellRd;
//				bool bReversX, bReversY;
//				bReversX = innerLoop>=3;
//				bReversY = outerLoop>=3;
//
//				vCellLu.x = checkingBlock.x*int(GLOBAL_SCALE);
//				vCellLu.y = checkingBlock.y*int(GLOBAL_SCALE);
//
//				vCellRu.x = checkingBlock.x*int(GLOBAL_SCALE) + int(GLOBAL_SCALE);
//				vCellRu.y = checkingBlock.y*int(GLOBAL_SCALE);
//
//				vCellLd.x = checkingBlock.x*int(GLOBAL_SCALE);
//				vCellLd.y = checkingBlock.y*int(GLOBAL_SCALE) + int(GLOBAL_SCALE);
//
//				vCellRd.x = checkingBlock.x*int(GLOBAL_SCALE) + int(GLOBAL_SCALE);
//				vCellRd.y = checkingBlock.y*int(GLOBAL_SCALE) + int(GLOBAL_SCALE);
//
//
//				if(PointToAABB(vCellLu, vLu, (int)GLOBAL_SCALE, (int)GLOBAL_SCALE))
//				{
//				//Угол принадлежащий vLu лежит внутри ячейки
//					D3DXVECTOR3 vTmp	= CornerLineToAABBIntersection(vLu, vRu, vCellLu, vCellLd, vCellRu, vCellRd);
//					D3DXVECTOR3 vTmp2	= CornerLineToAABBIntersection(vLu, vLd, vCellLu, vCellLd, vCellRu, vCellRd);
//					if(D3DXVec3LengthSq(&vTmp) < D3DXVec3LengthSq(&vTmp2))
//						vLuCor = vTmp;
//					else
//						vLuCor = vTmp2;
//
//					if(D3DXVec3LengthSq(&vLuCor) > D3DXVec3LengthSq(&vLuCorPrev))
//						vLuCorPrev = vLuCor;
//
//				}else if(PointToAABB(vCellLu, vRu, (int)GLOBAL_SCALE, (int)GLOBAL_SCALE)){
//				//Угол принадлежащий vRu лежит внутри ячейки
//					D3DXVECTOR3 vTmp	= CornerLineToAABBIntersection(vRu, vLu, vCellLu, vCellLd, vCellRu, vCellRd);
//					D3DXVECTOR3 vTmp2	= CornerLineToAABBIntersection(vRu, vRd, vCellLu, vCellLd, vCellRu, vCellRd);
//
//					if(D3DXVec3LengthSq(&vTmp) < D3DXVec3LengthSq(&vTmp2))
//						vRuCor = vTmp;
//					else
//						vRuCor = vTmp2;
//
//					if(D3DXVec3LengthSq(&vRuCor) > D3DXVec3LengthSq(&vRuCorPrev))
//						vRuCorPrev = vRuCor;
//
//				} else if (PointToAABB(vCellLu, vLd, (int)GLOBAL_SCALE, (int)GLOBAL_SCALE)){
//				//Угол принадлежащий vLd лежит внутри ячейки
//					D3DXVECTOR3 vTmp	= CornerLineToAABBIntersection(vLd, vLu, vCellLu, vCellLd, vCellRu, vCellRd);
//					D3DXVECTOR3 vTmp2	= CornerLineToAABBIntersection(vLd, vRd, vCellLu, vCellLd, vCellRu, vCellRd);
//
//					if(D3DXVec3LengthSq(&vTmp) < D3DXVec3LengthSq(&vTmp2))
//						vLdCor = vTmp;
//					else
//						vLdCor = vTmp2;
//
//					if(D3DXVec3LengthSq(&vLdCor) > D3DXVec3LengthSq(&vLdCorPrev))
//						vLdCorPrev = vLdCor;
//
//				} else if (PointToAABB(vCellLu, vRd, (int)GLOBAL_SCALE, (int)GLOBAL_SCALE)){
//				//Угол принадлежащий vRd лежит внутри ячейки
//					D3DXVECTOR3 vTmp	= CornerLineToAABBIntersection(vRd, vRu, vCellLu, vCellLd, vCellRu, vCellRd);
//					D3DXVECTOR3 vTmp2	= CornerLineToAABBIntersection(vRd, vLd, vCellLu, vCellLd, vCellRu, vCellRd);
//
//					if(D3DXVec3LengthSq(&vTmp) < D3DXVec3LengthSq(&vTmp2))
//						vLuCor = vTmp;
//					else
//						vLuCor = vTmp2;
//
//					if(D3DXVec3LengthSq(&vRdCor) > D3DXVec3LengthSq(&vRdCorPrev))
//						vRdCorPrev = vRdCor;
//
//				}else{
////Right
//					vRight = LineToAABBIntersection(vRu, vRd, vCellLu, vCellLd, vCellRu, vCellRd, bReversX, bReversY);
//					if(D3DXVec3LengthSq(&vRight) > D3DXVec3LengthSq(&vRightPrev)){
//						vRightPrev = vRight;
//					}
//
////Left
//					vLeft = LineToAABBIntersection(vLu, vLd, vCellLu, vCellLd, vCellRu, vCellRd, bReversX, bReversY);
//					if(D3DXVec3LengthSq(&vLeft) > D3DXVec3LengthSq(&vLeftPrev)){
//						vLeftPrev = vLeft;
//					}
//
//
////Backward
//					vBackward = LineToAABBIntersection(vLd, vRd, vCellLu, vCellLd, vCellRu, vCellRd, bReversX,
//bReversY); 					if(D3DXVec3LengthSq(&vBackward) > D3DXVec3LengthSq(&vBackwardPrev)){ 						vBackwardPrev = vBackward;
//					}
//
//
////Forward
//					vForward = LineToAABBIntersection(vLu, vRu, vCellLu, vCellLd, vCellRu, vCellRd, bReversX, bReversY);
//					if(D3DXVec3LengthSq(&vForward) > D3DXVec3LengthSq(&vForwardPrev)){
//						vForwardPrev = vForward;
//					}
//				}
//			}
//		}
////		CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
////			D3DXVECTOR3(m_PosX, m_PosY, 50) + vRightPrev,
////			0xffff0000,0xffff0000);
////		CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
////			D3DXVECTOR3(m_PosX, m_PosY, 50) + vLeftPrev,
////			0xffff0000,0xffff0000);
////		CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
////			D3DXVECTOR3(m_PosX, m_PosY, 50) + vForwardPrev,
////			0xffff0000,0xffff0000);
////		CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
////			D3DXVECTOR3(m_PosX, m_PosY, 50) + vBackwardPrev,
////			0xffff0000,0xffff0000);
//
//		Velocity += vRightPrev + vLeftPrev + vForwardPrev + vBackwardPrev + vLuCorPrev + vRuCorPrev + vLdCorPrev
//+vRdCorPrev;
//
////		CHelper::Create(1,0)->Line(D3DXVECTOR3(m_PosX, m_PosY, 50),
////			D3DXVECTOR3(m_PosX, m_PosY, 50) + Velocity*10,
////			0xffffffff,0xffff0000);
//
//	}
//
//
////	Velocity = Vec3Truncate(Velocity, m_maxSpeed);
//	m_PosX += Velocity.x;
//	m_PosY += Velocity.y;
//
//}

// D3DXVECTOR3 CMatrixRobotAI::LineToAABBIntersection(const D3DXVECTOR2 &s,const D3DXVECTOR2 &e, const D3DXVECTOR2
// &vLu,const D3DXVECTOR2 &vLd,const D3DXVECTOR2 &vRu,const D3DXVECTOR2 &vRd, bool revers_x, bool revers_y)
//{
//	if(!g_MatrixMap->PlaceIsEmpty(m_Unit[0].m_Kind-1, 1, int(vLu.x / int(GLOBAL_SCALE_MOVE)), int(vLu.y /
//int(GLOBAL_SCALE_MOVE)))){ 		int line = 0;
//
//		float u1 = 0,u2 = 0,u4 = 0,u8 = 0, t1 = 0, t2 = 0, t4 = 0, t8 = 0;
//
//		line = 0;
////line1(-)top
//		if(IntersectLine(s, e,	vLu, vRu, &t1, &u1) && t1 >= 0.0f && t1 <= 1.0 && u1 >= 0.0f && u1 <= 1.0f){
//			line |= 1;
//		}
////line2(|)left
//		if(IntersectLine(s, e,	vLu, vLd, &t2, &u2) && t2 >= 0.0f && t2 <= 1.0 && u2 >= 0.0f && u2 <= 1.0f){
//			line |= 2;
//		}
//
////line3(|)right
//		if(IntersectLine(s, e, vRu, vRd, &t4, &u4) && t4 >= 0.0f && t4 <= 1.0 && u4 >= 0.0f && u4 <= 1.0f){
//			line |= 4;
//		}
//
////line4(-)bottom
//		if(IntersectLine(s, e,	vLd, vRd, &t8, &u8) && t8 >= 0.0f && t8 <= 1.0 && u8 >= 0.0f && u8 <= 1.0f){
//			line |= 8;
//		}
//
//		if(line != 0){
//	/*CHelper::Create(1,0)->Line(D3DXVECTOR3(s.x, s.y, 1), D3DXVECTOR3(e.x, e.y, 1),0xffffffff,0xffffffff);*/
///*
//
//
//	CHelper::Create(1,0)->Line(D3DXVECTOR3(vLu.x, vLu.y, 1),
//						 D3DXVECTOR3(vRu.x, vRu.y, 1),
//						 0xffff0000,0xffff0000);
//	CHelper::Create(1,0)->Line(D3DXVECTOR3(vLu.x, vLu.y, 1),
//						 D3DXVECTOR3(vLd.x, vLd.y, 1),
//						 0xffff0000,0xffff0000);
//	CHelper::Create(1,0)->Line(D3DXVECTOR3(vRu.x, vRu.y, 1),
//						 D3DXVECTOR3(vRd.x, vRd.y, 1),
//						 0xffff0000,0xffff0000);
//	CHelper::Create(1,0)->Line(D3DXVECTOR3(vLd.x, vLd.y, 1),
//						 D3DXVECTOR3(vRd.x, vRd.y, 1),
//						 0xffff0000,0xffff0000);
//*/
//		}
//		D3DXVECTOR2 r, r2;
//		if(line==(2|4)) {
//			if(!revers_y) {
//				r=D3DXVECTOR2(0.0f,min(1.0f-u2,1.0f-u4)*GLOBAL_SCALE_MOVE);
//
////				if((1.0f-u2)<(1.0f-u4)) HelperT(vLd-r,vLd);
////				else HelperT(vRd-r,vRd);
//
//				return D3DXVECTOR3(r.x, r.y, 0);
//			} else {
//				r=D3DXVECTOR2(0.0f,(min(u2,u4))*GLOBAL_SCALE_MOVE);
//
////				if((u2)<(u4)) HelperT(vLu+r,vLu);
////				else HelperT(vRu+r,vRu);
//
//				return D3DXVECTOR3(-r.x, -r.y, 0);
//			}
//
//		} else if(line==(1|8)) {
//			if(!revers_x) {
//				r=D3DXVECTOR2(min(1.0f-u1,1.0f-u8)*GLOBAL_SCALE_MOVE,0.0f);
//
////				if((1.0f-u2)<(1.0f-u4)) HelperT(vRu-r,vRu);
////				else HelperT(vRd-r,vRd);
//
//				return D3DXVECTOR3(r.x, r.y, 0);
//			} else {
//				r=D3DXVECTOR2((min(u1,u8))*GLOBAL_SCALE_MOVE,0.0f);
//
////				if((u2)<(u4)) HelperT(vLu+r,vLu);
////				else HelperT(vLd+r,vLd);
//
//				return D3DXVECTOR3(-r.x, -r.y, 0);
//			}
//		} else if(line == (1|4)) {
//			r=D3DXVECTOR2((1.0f - u1)*GLOBAL_SCALE_MOVE, 0.0f);
//			r2=D3DXVECTOR2(0.0f, u4*GLOBAL_SCALE_MOVE);
//
//	//		HelperT(vRu - r,vRu+r2);
//	//		HelperT(vRu - r,vRu);
//	//		HelperT(vRu,vRu+r2);
//
//			if((1.0f - u1) < u4){
//				return D3DXVECTOR3(r.x, r.y, 0);
//			}
//			else{
//				return D3DXVECTOR3(-r2.x, -r2.y, 0);
//
//			}
//		} else if(line == (8|4)) {
//			r=D3DXVECTOR2((1.0f - u8)*GLOBAL_SCALE_MOVE, 0.0f);
//			r2=D3DXVECTOR2(0.0f, (1.0f - u4)*GLOBAL_SCALE_MOVE);
//
//	//		HelperT(vRd - r,vRd-r2);
//	//		HelperT(vRd - r,vRd);
//	//		HelperT(vRd,vRd-r2);
//
//
//			if((1.0f - u8) < (1.0f - u4)){
//				return D3DXVECTOR3(r.x, r.y, 0);
//			}
//			else{
//				return D3DXVECTOR3(r2.x, r2.y, 0);
//
//			}
//		} else if(line == (1|2)) {
//			r=D3DXVECTOR2(u1*GLOBAL_SCALE_MOVE, 0.0f);
//			r2=D3DXVECTOR2(0.0f, u2*GLOBAL_SCALE_MOVE);
//
//	//		HelperT(vLu, vLu + r);
//	//		HelperT(vLu, vLu + r2);
//	//		HelperT(vLu + r2, vLu + r);
//
//			if(u1 < u2){
//				return D3DXVECTOR3(-r.x, -r.y, 0);
//			}
//			else{
//				return D3DXVECTOR3(-r2.x, -r2.y, 0);
//			}
//		} else if(line == (8|2)) {
//			r=D3DXVECTOR2(u8*GLOBAL_SCALE_MOVE, 0.0f);
//			r2=D3DXVECTOR2(0.0f, (1.0f - u2)*GLOBAL_SCALE_MOVE);
//
//	//		HelperT(vLd, vLd + r);
//	//		HelperT(vLd, vLd - r2);
//	//		HelperT(vLd - r2,vLd + r);
//
//			if(u8 < (1.0f - u2)){
//				return D3DXVECTOR3(-r.x, -r.y, 0);
//			}
//			else{
//				return D3DXVECTOR3(r2.x, r2.y, 0);
//			}
//		}
//		else return D3DXVECTOR3(0,0,0);
//	}
//	return D3DXVECTOR3(0,0,0);
//}

// D3DXVECTOR3 CMatrixRobotAI::CornerLineToAABBIntersection(const D3DXVECTOR2 &s,const D3DXVECTOR2 &e, const D3DXVECTOR2
// &vLu,const D3DXVECTOR2 &vLd,const D3DXVECTOR2 &vRu,const D3DXVECTOR2 &vRd)
//{
//	if(!g_MatrixMap->PlaceIsEmpty(m_Unit[0].m_Kind-1, 1, int(vLu.x / int(GLOBAL_SCALE_MOVE)), int(vLu.y /
//int(GLOBAL_SCALE_MOVE)))){ 		int line = 0;
//
//		float u1 = 0,u2 = 0,u4 = 0,u8 = 0, t1 = 0, t2 = 0, t4 = 0, t8 = 0;
//
////line1(-)top
//		if(IntersectLine(s, e,	vLu, vRu, &t1, &u1) && t1 >= 0.0f && t1 <= 1.0 && u1 >= 0.0f && u1 <= 1.0f){
//			line = 1;
//		}
////line2(|)left
//		if(IntersectLine(s, e,	vLu, vLd, &t2, &u2) && t2 >= 0.0f && t2 <= 1.0 && u2 >= 0.0f && u2 <= 1.0f){
//			line = 2;
//		}
//
////line3(|)right
//		if(IntersectLine(s, e, vRu, vRd, &t4, &u4) && t4 >= 0.0f && t4 <= 1.0 && u4 >= 0.0f && u4 <= 1.0f){
//			line = 4;
//		}
//
////line4(-)bottom
//		if(IntersectLine(s, e,	vLd, vRd, &t8, &u8) && t8 >= 0.0f && t8 <= 1.0 && u8 >= 0.0f && u8 <= 1.0f){
//			line = 8;
//		}
//
//
//		if(line != 0){
////CHelper::Create(1,0)->Line(D3DXVECTOR3(s.x, s.y, 1), D3DXVECTOR3(e.x, e.y, 1),0xffffffff,0xffffffff);
///*
// CHelper::Create(1,0)->Line(D3DXVECTOR3(vLu.x, vLu.y, 1),
//						 D3DXVECTOR3(vRu.x, vRu.y, 1),
//						 0xffff0000,0xffff0000);
// CHelper::Create(1,0)->Line(D3DXVECTOR3(vLu.x, vLu.y, 1),
//						 D3DXVECTOR3(vLd.x, vLd.y, 1),
//						 0xffff0000,0xffff0000);
// CHelper::Create(1,0)->Line(D3DXVECTOR3(vRu.x, vRu.y, 1),
//						 D3DXVECTOR3(vRd.x, vRd.y, 1),
//						 0xffff0000,0xffff0000);
// CHelper::Create(1,0)->Line(D3DXVECTOR3(vLd.x, vLd.y, 1),
//						 D3DXVECTOR3(vRd.x, vRd.y, 1),
//						 0xffff0000,0xffff0000);
//*/
//		}
//
//		if(line == 1){
//			D3DXVECTOR2  napr = e - s;
//			napr *= t1;
////			HelperT(s, s + napr);
//			return D3DXVECTOR3(napr.x, napr.y, 0);
//		} else if(line == 2){
//			D3DXVECTOR2  napr = e - s;
//			napr *= t2;
////			HelperT(s, s + napr);
//			return D3DXVECTOR3(napr.x, napr.y, 0);
//
//		} else if(line == 4){
//			D3DXVECTOR2  napr = e - s;
//			napr *= t4;
////			HelperT(s, s + napr);
//			return D3DXVECTOR3(napr.x, napr.y, 0);
//
//		} else if(line == 8){
//			D3DXVECTOR2  napr = e - s;
//			napr *= t8;
////			HelperT(s, s + napr);
//			return D3DXVECTOR3(napr.x, napr.y, 0);
//		}
//		else return D3DXVECTOR3(0,0,0);
//	}
//	return D3DXVECTOR3(0,0,0);
//}

// void CMatrixRobotAI::Load(CBuf & buf, CTemporaryLoadData *)
//{
//    DTRACE();
//
//
//	m_PosX=float(buf.Int());
//	m_PosY=float(buf.Int());
//
//	m_PosX=GLOBAL_SCALE*(m_PosX+buf.Float());
//    m_PosY=GLOBAL_SCALE*(m_PosY+buf.Float());
//
//	m_Side=buf.Byte();
//
//    bool arm = false;
//
//	int cnt=buf.Byte();
//	for(int i=0;i<cnt;i++)
//    {
//		ERobotUnitType type = (ERobotUnitType)buf.Byte();
//		ERobotUnitKind kind = (ERobotUnitKind)buf.Byte();
//		UnitInsert(i,type,kind);
//        float a = buf.Float();
//
//        if (type == MRT_ARMOR) arm = true;
//
//        if (type == MRT_CHASSIS)
//        {
//            m_Forward.z = 0;
//            SinCos(a, &m_Forward.x, &m_Forward.y);
//            (*(DWORD *)&m_Forward.x) ^= 0x80000000;
//            m_Unit[i].m_Angle = 0;
//            m_HullForward = m_Forward;
//        } else
//        {
//            m_Unit[i].m_Angle = a;
//        }
//
//        D3DXMatrixIdentity(&m_Unit[i].m_Matrix);
//	}
//
//    D3DXMatrixIdentity(&m_Core->m_Matrix);
//
//	m_Core->m_ShadowType = (EShadowType)buf.Byte();
////m_ShadowType=0;
//	m_Core->m_ShadowSize=buf.Word();
//
//    m_CurrState = ROBOT_SUCCESSFULLY_BUILD;
//
//    if (!arm)
//    {
//        g_MatrixMap->StaticDelete(this);
//        return;
//    }
//
//    WeaponSelectMatrix();
//    RobotWeaponInit();
//	CalcRobotMass();
//
//    RChange(MR_Graph);
//    RNeed(MR_Graph);
//
//    SwitchAnimation(ANIMATION_STAY);
//}

void robot_weapon_hit(
    CMatrixMapStatic *hit,
    const D3DXVECTOR3 &pos,
    uintptr_t user,
    [[maybe_unused]] DWORD flags)
{
    CMatrixMapStatic *obj = CMatrixMapStatic::GetFirstLogic();
    while (obj) {
        if (user == uintptr_t(obj)) {
            if (obj->AsRobot()->m_CurrState != ROBOT_DIP) {
                obj->AsRobot()->HitTo(hit, pos);
            }
            return;
        }
        obj = obj->GetNextLogic();
    }
}

void CMatrixRobotAI::HitTo(
    CMatrixMapStatic *hit,
    [[maybe_unused]] const D3DXVECTOR3 &pos)
{
    if (IS_TRACE_STOP_OBJECT(hit)) {
        if (GetEnv()->m_Target == hit)
            GetEnv()->m_LastHitEnemy = GetEnv()->m_LastHitTarget = g_MatrixMap->GetTime();
        else if (hit->GetObjectType() == OBJECT_TYPE_BUILDING)
            ;
        else if (hit->GetSide() != GetSide())
            GetEnv()->m_LastHitEnemy = g_MatrixMap->GetTime();
        else
            GetEnv()->m_LastHitFriendly = g_MatrixMap->GetTime();

        // if(GetSide()!=PLAYER_SIDE) {
        //    CMatrixSideUnit * side=g_MatrixMap->GetSideById(GetSide());
        //    side->m_Team[GetTeam()].m_War=true;
        //}

        if (hit->GetObjectType() ==
            OBJECT_TYPE_ROBOTAI) {  // Если робот стреляет в пушку и мы в него попали то робот переключается на нас.
            CMatrixRobotAI *robot = (CMatrixRobotAI *)hit;

            if (robot != this && robot->GetSide() != GetSide() && !robot->m_Environment.SearchEnemy(this))
                robot->m_Environment.AddToList(this);

            if (robot->GetEnv()->m_TargetAttack != NULL &&
                robot->GetEnv()->m_TargetAttack->GetObjectType() == OBJECT_TYPE_CANNON &&
                robot->GetEnv()->SearchEnemy(this) && (g_MatrixMap->GetTime() - GetEnv()->m_TargetChange) > 1000) {
                GetEnv()->UpdatePreviousAttackTarget();
                robot->GetEnv()->m_TargetAttack = this;
                GetEnv()->m_TargetChange = g_MatrixMap->GetTime();
            }
        }
    }
}

void CMatrixRobotAI::RobotWeaponInit() {
    int Weap = 0;
    for (int C = 0; C < m_UnitCnt; C++) {
        if (m_Unit[C].m_Type == MRT_WEAPON) {
            switch (m_Unit[C].u1.s1.m_Kind) {
                case RUK_WEAPON_MACHINEGUN:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_VOLCANO);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_VOLCANO_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_VOLCANO_COOL];
                    break;
                case RUK_WEAPON_CANNON:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_GUN);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_GUN_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_GUN_COOL];

                    break;
                case RUK_WEAPON_MISSILE:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_HOMING_MISSILE);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_HOMING_MISSILE_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_HOMING_MISSILE_COOL];

                    break;
                case RUK_WEAPON_FLAMETHROWER:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_FLAMETHROWER);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_FLAMETHROWER_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_FLAMETHROWER_COOL];

                    break;
                case RUK_WEAPON_MORTAR:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_BOMB);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_BOMB_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_BOMB_COOL];

                    break;
                case RUK_WEAPON_LASER:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_LASER);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_LASER_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_LASER_COOL];

                    break;
                case RUK_WEAPON_BOMB:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_BIGBOOM);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = 10;
                    m_Weapons[Weap].m_CoolDownMod = 10;

                    break;
                case RUK_WEAPON_PLASMA:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_PLASMA);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_PLASMA_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_PLASMA_COOL];

                    break;
                case RUK_WEAPON_ELECTRIC:
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, NULL, WEAPON_LIGHTENING);
                    m_Weapons[Weap].m_Unit = &m_Unit[C];
                    m_Weapons[Weap].m_HeatMod = g_Config.m_Overheat[WEAPON_LIGHTENING_HEAT];
                    m_Weapons[Weap].m_CoolDownMod = g_Config.m_Overheat[WEAPON_LIGHTENING_COOL];

                    break;
                case RUK_WEAPON_REPAIR:
                    m_Weapons[Weap].m_Unit = m_Unit + C;
                    m_Weapons[Weap].m_HeatMod = 10;
                    m_Weapons[Weap].m_CoolDownMod = 10;
                    m_Weapons[Weap].CreateEffect((uintptr_t)this, &robot_weapon_hit, WEAPON_REPAIR);

                    break;

                default:
                    break;
            }
            m_Weapons[Weap].SetOwner(this);
            m_Weapons[Weap].m_CoolDownPeriod = 0;
            m_Weapons[Weap].m_HeatPeriod = 0;
            m_Weapons[Weap].m_Heat = 0;
            m_Weapons[Weap].m_On = true;
            Weap++;
        }
    }
    m_WeaponsCnt = Weap;
}

void CMatrixRobotAI::CalcRobotMass() {
    m_HaveRepair = 0;

    bool normalweapon = false;

    float hp = 0;
    for (int nC = 0; nC < m_UnitCnt; nC++) {
        if (m_Unit[nC].m_Type == MRT_CHASSIS) {
            switch (m_Unit[nC].u1.s1.m_Kind) {
                case RUK_CHASSIS_PNEUMATIC:
                    m_SpeedWaterCorr = g_Config.m_ItemChars[CHASSIS1_MOVE_WATER_CORR];
                    m_SpeedSlopeCorrDown = g_Config.m_ItemChars[CHASSIS1_MOVE_SLOPE_CORR_DOWN];
                    m_SpeedSlopeCorrUp = g_Config.m_ItemChars[CHASSIS1_MOVE_SLOPE_CORR_UP];
                    m_maxSpeed = g_Config.m_ItemChars[CHASSIS1_MOVE_SPEED];
                    m_maxRotationSpeed = g_Config.m_ItemChars[CHASSIS1_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[CHASSIS1_STRUCTURE];
                    break;
                case RUK_CHASSIS_WHEEL:
                    m_SpeedWaterCorr = g_Config.m_ItemChars[CHASSIS2_MOVE_WATER_CORR];
                    m_SpeedSlopeCorrDown = g_Config.m_ItemChars[CHASSIS2_MOVE_SLOPE_CORR_DOWN];
                    m_SpeedSlopeCorrUp = g_Config.m_ItemChars[CHASSIS2_MOVE_SLOPE_CORR_UP];
                    m_maxSpeed = g_Config.m_ItemChars[CHASSIS2_MOVE_SPEED];
                    m_maxRotationSpeed = g_Config.m_ItemChars[CHASSIS2_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[CHASSIS2_STRUCTURE];
                    break;
                case RUK_CHASSIS_TRACK:
                    m_SpeedWaterCorr = g_Config.m_ItemChars[CHASSIS3_MOVE_WATER_CORR];
                    m_SpeedSlopeCorrDown = g_Config.m_ItemChars[CHASSIS3_MOVE_SLOPE_CORR_DOWN];
                    m_SpeedSlopeCorrUp = g_Config.m_ItemChars[CHASSIS3_MOVE_SLOPE_CORR_UP];
                    m_maxSpeed = g_Config.m_ItemChars[CHASSIS3_MOVE_SPEED];
                    m_maxRotationSpeed = g_Config.m_ItemChars[CHASSIS3_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[CHASSIS3_STRUCTURE];
                    break;
                case RUK_CHASSIS_HOVERCRAFT:
                    m_SpeedWaterCorr = g_Config.m_ItemChars[CHASSIS4_MOVE_WATER_CORR];
                    m_SpeedSlopeCorrDown = g_Config.m_ItemChars[CHASSIS4_MOVE_SLOPE_CORR_DOWN];
                    m_SpeedSlopeCorrUp = g_Config.m_ItemChars[CHASSIS4_MOVE_SLOPE_CORR_UP];
                    m_maxSpeed = g_Config.m_ItemChars[CHASSIS4_MOVE_SPEED];
                    m_maxRotationSpeed = g_Config.m_ItemChars[CHASSIS4_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[CHASSIS4_STRUCTURE];
                    break;
                case RUK_CHASSIS_ANTIGRAVITY:
                    m_SpeedWaterCorr = g_Config.m_ItemChars[CHASSIS5_MOVE_WATER_CORR];
                    m_SpeedSlopeCorrDown = g_Config.m_ItemChars[CHASSIS5_MOVE_SLOPE_CORR_DOWN];
                    m_SpeedSlopeCorrUp = g_Config.m_ItemChars[CHASSIS5_MOVE_SLOPE_CORR_UP];
                    m_maxSpeed = g_Config.m_ItemChars[CHASSIS5_MOVE_SPEED];
                    m_maxRotationSpeed = g_Config.m_ItemChars[CHASSIS5_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[CHASSIS5_STRUCTURE];
                    break;
            }
        }
        if (m_Unit[nC].m_Type == MRT_ARMOR) {
            switch (m_Unit[nC].u1.s1.m_Kind) {
                case RUK_ARMOR_BIREX:
                    m_maxHullSpeed = g_Config.m_ItemChars[ARMOR1_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[ARMOR1_STRUCTURE];
                    break;
                case RUK_ARMOR_DIPLOID:
                    m_maxHullSpeed = g_Config.m_ItemChars[ARMOR2_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[ARMOR2_STRUCTURE];
                    break;
                case RUK_ARMOR_PARAGON:
                    m_maxHullSpeed = g_Config.m_ItemChars[ARMOR3_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[ARMOR3_STRUCTURE];
                    break;
                case RUK_ARMOR_TRIDENT:
                    m_maxHullSpeed = g_Config.m_ItemChars[ARMOR4_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[ARMOR4_STRUCTURE];
                    break;
                case RUK_ARMOR_FULLSTACK:
                    m_maxHullSpeed = g_Config.m_ItemChars[ARMOR5_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[ARMOR5_STRUCTURE];
                    break;
                case RUK_ARMOR_MONOSTACK:
                    m_maxHullSpeed = g_Config.m_ItemChars[ARMOR6_ROTATION_SPEED];
                    hp += g_Config.m_ItemChars[ARMOR6_STRUCTURE];
                    break;
            }
        }
        if (m_Unit[nC].m_Type == MRT_WEAPON) {
            if (m_Unit[nC].u1.s1.m_Kind == RUK_WEAPON_REPAIR)
                m_HaveRepair = 1;
            else if (m_Unit[nC].u1.s1.m_Kind != RUK_WEAPON_BOMB)
                normalweapon = true;
        }
    }
    if (m_HaveRepair && !normalweapon)
        m_HaveRepair = 2;

    CBlockPar *bp = g_MatrixData->BlockGet(PAR_SOURCE_CHARS)->BlockGet(L"Heads");
    const wchar *hn = L"";

    for (int nC = m_UnitCnt - 1; nC >= 0; --nC) {
        if (m_Unit[nC].m_Type == MRT_HEAD) {
            if (m_Unit[nC].u1.s1.m_Kind == RUK_HEAD_BLOCKER) {
                hn = L"S";
            }
            else if (m_Unit[nC].u1.s1.m_Kind == RUK_HEAD_DYNAMO) {
                hn = L"D";
            }
            else if (m_Unit[nC].u1.s1.m_Kind == RUK_HEAD_LOCKATOR) {
                hn = L"L";
            }
            else if (m_Unit[nC].u1.s1.m_Kind == RUK_HEAD_FIREWALL) {
                hn = L"F";
            }
            break;
        }
    }

    float cool_down = 0;
    float fire_dist = 0;
    float overheat = 0;

    m_LightProtect = 0;
    m_BombProtect = 0;
    m_AimProtect = 0;
    m_RadarRadius = g_Config.m_RobotRadarR;

    bp = bp->BlockGetNE(hn);
    if (bp) {
        hp += bp->ParGetNE(L"HIT_POINT_ADD").GetInt();

        cool_down = float(bp->ParGetNE(L"COOL_DOWN").GetDouble() / 100.0f);
        if (cool_down < -1.0f)
            cool_down = -1.0f;

        fire_dist = float(bp->ParGetNE(L"FIRE_DISTANCE").GetDouble() / 100.0f);
        if (fire_dist < -1.0f)
            fire_dist = -1.0f;

        overheat = float(bp->ParGetNE(L"OVERHEAT").GetDouble() / 100.0f);
        if (overheat < -1.0f)
            overheat = -1.0f;

        float up = float(bp->ParGetNE(L"CHASSIS_SPEED").GetDouble() / 100.0f);
        if (up < -1.0f)
            up = -1.0f;
        m_maxSpeed += m_maxSpeed * up;
        m_maxRotationSpeed += m_maxRotationSpeed * up;

        up = float(bp->ParGetNE(L"RADAR_DISTANCE").GetDouble() / 100.0f);
        if (up < -1.0f)
            up = -1.0f;
        m_RadarRadius += m_RadarRadius * up;

        m_LightProtect = float(bp->ParGetNE(L"LIGHT_PROTECT").GetDouble() / 100.0f);
        if (m_LightProtect < 0)
            m_LightProtect = 0;
        else if (m_LightProtect > 1)
            m_LightProtect = 1;

        m_BombProtect = float(bp->ParGetNE(L"BOMB_PROTECT").GetDouble() / 100.0f);
        if (m_BombProtect < 0)
            m_BombProtect = 0;
        else if (m_BombProtect > 1)
            m_BombProtect = 1;

        m_AimProtect = float(bp->ParGetNE(L"AIM_PROTECT").GetDouble() / 100.0f);
        if (m_AimProtect < 0)
            m_AimProtect = 0;
        else if (m_AimProtect > 1)
            m_AimProtect = 1;
    }

    InitMaxHitpoint(hp);
    float tmp_min = 1E30f, tmp_max = -1E30f, r_min = 1e30f;

    int cnt = 0;
    while (cnt < m_WeaponsCnt) {
        m_Weapons[cnt].ModifyCoolDown(cool_down);
        m_Weapons[cnt].ModifyDist(fire_dist);

        m_Weapons[cnt].m_HeatMod =
                Float2Int(float(m_Weapons[cnt].m_HeatMod) + float(m_Weapons[cnt].m_HeatMod) * overheat);

        if (m_Weapons[cnt].GetWeaponType() == WEAPON_BIGBOOM) {
            cnt++;
            continue;
        }
        if (m_Weapons[cnt].GetWeaponType() == WEAPON_REPAIR) {
            r_min = std::min(r_min, m_Weapons[cnt].GetWeaponDist());
            cnt++;
            continue;
        }
        if (m_Weapons[cnt].GetWeaponDist() < tmp_min) {
            tmp_min = m_Weapons[cnt].GetWeaponDist();
        }
        if (m_Weapons[cnt].GetWeaponDist() > tmp_max) {
            tmp_max = m_Weapons[cnt].GetWeaponDist();
        }
        cnt++;
    }
    if (tmp_max < 0.0f) {
        m_MaxFireDist = m_MinFireDist = 0.0f;
    }
    else {
        m_MaxFireDist = tmp_max;
        m_MinFireDist = tmp_min;
    }
    if (r_min > 1e20f)
        m_RepairDist = 0;
    else
        m_RepairDist = r_min;
}

// A robot on a base's lift (leaving it, or capturing the base) stands off the move grid. The path check that
// sorts the enemies a robot sees into reachable and ignored failed there both ways: the robot ignored every
// enemy it saw for 5 s at a time, and every enemy ignored it, point-blank. Seen and in reach is enough there
// with the LiftSight switch (Planetary Battles Online mod); the original game keeps the check.
bool CMatrixRobotAI::OffMoveGrid(const CPoint &from, const CPoint &to) {
    const auto off = ModHooks::hooks().off_move_grid;  // the Planetary Battles Online mod's
    return Mods::switches().lift_sight && off && off(*this, from, to);
}

void CMatrixRobotAI::GatherInfo(int type) {
    DTRACE();

    CalcStrength();
    DCP();

    //    m_GatherPeriod += ms;

    /*    CMatrixGroup * my_group = g_MatrixMap->GetSideById(m_Side)->GetGroup(m_Group, m_Team);
        if(my_group) {
            m_GroupSpeed = my_group->GetGroupSpeed();
        }*/

    //    if(m_GatherPeriod >= GATHER_PERIOD) m_GatherPeriod = 0;
    //    else return;

    CMatrixMapStatic *obj = CMatrixMapStatic::GetFirstLogic();
    DCP();

    if (type == 0) {
        // Look
        while (obj) {
            DCP();
            if (obj->IsLiveRobot() && obj != this && obj->GetSide() != m_Side) {
                CMatrixRobotAI *robot = (CMatrixRobotAI *)obj;
                D3DXVECTOR3 enemy_napr = D3DXVECTOR3(robot->m_PosX, robot->m_PosY, 0) - D3DXVECTOR3(m_PosX, m_PosY, 0);

                D3DXVECTOR3 en_norm(0, 0, 0);
                D3DXVec3Normalize(&en_norm, &enemy_napr);
                float cos = m_HullForward.x * en_norm.x + m_HullForward.y * en_norm.y;
                float angle_rad = (float)acos(cos);

                float dist_enemy = D3DXVec3LengthSq(&enemy_napr);
                DCP();

                if (dist_enemy <= POW2(std::max(robot->m_MaxFireDist, m_MaxFireDist) *
                                       1.1) /*(D3DXVec3LengthSq(&enemy_napr) <= m_MinFireDist*m_MinFireDist) ||
                                               (D3DXVec3LengthSq(&enemy_napr) <= m_MaxFireDist*m_MaxFireDist &&
                                               angle_rad <= ROBOT_FOV)*/
                    && robot->m_CurrState != ROBOT_DIP) {
                    if (Mods::switches().point_blank_sight && g_MatrixMap->HasPointBlankSight(this, robot)) {
                        if (!m_Environment.SearchEnemy(robot))
                            m_Environment.AddToList(robot);
                    }
                    else if (g_MatrixMap->IsLogicVisible(this, robot, 0.0f)) {
                        DCP();
                        if (!m_Environment.SearchEnemy(robot) && !m_Environment.IsIgnore(robot)) {
                            DCP();

                            CMatrixSideUnit *side = g_MatrixMap->GetSideById(GetSide());
                            int listcnt = 0;
                            int dist = 0;
                            CPoint p_from(m_MapX, m_MapY);
                            CPoint p_to(robot->m_MapX, robot->m_MapY);

                            side->BufPrepare();

                            float d = sqrt(float(p_from.Dist2(p_to)));
                            float z = fabs(g_MatrixMap->GetZ(robot->m_PosX, robot->m_PosY) -
                                           g_MatrixMap->GetZ(m_PosX, m_PosY));

                            /*if((z/(d*GLOBAL_SCALE_MOVE))>=tan(BARREL_TO_SHOT_ANGLE)) {
                                m_Environment.AddIgnore(robot);
                            } else*/
                            if (OffMoveGrid(p_from, p_to)) {
                                m_Environment.AddToList(robot);
                            }
                            else if (g_MatrixMap->PlaceList(
                                        m_Unit[0].u1.s1.m_Kind - 1, p_from, p_to,
                                        Float2Int(GetMaxFireDist() / GLOBAL_SCALE_MOVE /*+ROBOT_MOVECELLS_PER_SIZE*/),
                                        false, side->m_PlaceList, &listcnt, &dist)) {
                                if (POW2(dist / 4) < p_from.Dist2(p_to)) {
                                    m_Environment.AddToList(robot);
                                }
                                else {
                                    m_Environment.AddIgnore(robot);
                                }
                            }
                            else
                                m_Environment.AddIgnore(robot);
                        }
                    }
                    DCP();
                    /*                D3DXVECTOR3 rem;
                                    CMatrixMapStatic* trace_res = NULL;
                                    trace_res = g_MatrixMap->Trace(&rem, GetGeoCenter(), robot->GetGeoCenter(),
                       TRACE_ANYOBJECT|TRACE_NONOBJECT|TRACE_OBJECTSPHERE|TRACE_SKIP_INVISIBLE, this);
                                    if((IS_TRACE_STOP_OBJECT(trace_res) && trace_res == robot) &&
                       !m_Environment.SearchEnemy(robot)){ m_Environment.AddToList(obj); } else { D3DXVECTOR3
                       v1=GetGeoCenter(); v1.z+=50.0f; trace_res = g_MatrixMap->Trace(&rem, v1, robot->GetGeoCenter(),
                       TRACE_ANYOBJECT|TRACE_NONOBJECT|TRACE_OBJECTSPHERE|TRACE_SKIP_INVISIBLE, this);
                                        if((IS_TRACE_STOP_OBJECT(trace_res) && trace_res == robot) &&
                       !m_Environment.SearchEnemy(robot)){ m_Environment.AddToList(obj);
                                        }
                                    }*/
                }
                else {
                    DCP();
                    if (/*robot->m_FireTarget != this && */ dist_enemy >
                        POW2(std::max(robot->m_MaxFireDist, m_MaxFireDist) * 1.4))
                        m_Environment.RemoveFromListSlowly(obj);
                }
                DCP();
            }
            else if (obj->IsLiveCannon() && obj->AsCannon()->m_CurrState != CANNON_UNDER_CONSTRUCTION &&
                     obj->GetSide() != m_Side) {
                CMatrixCannon *cannon = (CMatrixCannon *)obj;
                D3DXVECTOR3 enemy_napr = cannon->GetGeoCenter() - D3DXVECTOR3(m_PosX, m_PosY, 0);

                D3DXVECTOR3 en_norm(0, 0, 0);
                D3DXVec3Normalize(&en_norm, &enemy_napr);
                float cos = m_HullForward.x * en_norm.x + m_HullForward.y * en_norm.y;
                float angle_rad = (float)acos(cos);

                float dist_enemy = D3DXVec3LengthSq(&enemy_napr);

                DCP();
                if (dist_enemy <=
                            POW2(std::max(cannon->GetFireRadius() * 1.01,
                                     m_MaxFireDist *
                                             1.1)) /*(D3DXVec3LengthSq(&enemy_napr) <= m_MinFireDist*m_MinFireDist)*/
                    /* || (D3DXVec3LengthSq(&enemy_napr) <= m_MaxFireDist*m_MaxFireDist && angle_rad <= ROBOT_FOV) */
                    && cannon->m_CurrState != CANNON_DIP) {
                    if (Mods::switches().point_blank_sight && g_MatrixMap->HasPointBlankSight(this, cannon)) {
                        if (!m_Environment.SearchEnemy(cannon))
                            m_Environment.AddToList(cannon);
                    }
                    else if (g_MatrixMap->IsLogicVisible(this, cannon, 0.0f)) {
                        if (!m_Environment.SearchEnemy(cannon) && !m_Environment.IsIgnore(cannon)) {
                            DCP();

                            CMatrixSideUnit *side = g_MatrixMap->GetSideById(GetSide());
                            int listcnt = 0;
                            int dist = 0;
                            CPoint p_from(m_MapX, m_MapY);
                            CPoint p_to(Float2Int(cannon->m_Pos.x / GLOBAL_SCALE_MOVE),
                                        Float2Int(cannon->m_Pos.y / GLOBAL_SCALE_MOVE));

                            side->BufPrepare();

                            float d = sqrt(float(p_from.Dist2(p_to)));
                            // float
                            // z=fabs(g_MatrixMap->GetZ(cannon->m_Pos.x,cannon->m_Pos.y)-g_MatrixMap->GetZ(m_PosX,m_PosY));
                            float z = fabs(cannon->GetGeoCenter().z - GetGeoCenter().z);

                            if ((z / (d * GLOBAL_SCALE_MOVE)) >= tan(BARREL_TO_SHOT_ANGLE)) {
                                m_Environment.AddIgnore(cannon);
                            }
                            else if (OffMoveGrid(p_from, p_to)) {
                                m_Environment.AddToList(cannon);
                            }
                            else if (g_MatrixMap->PlaceList(m_Unit[0].u1.s1.m_Kind - 1, p_from, p_to,
                                                            Float2Int(GetMaxFireDist() /
                                                                      GLOBAL_SCALE_MOVE /*+ROBOT_MOVECELLS_PER_SIZE*/),
                                                            false, side->m_PlaceList, &listcnt, &dist)) {
                                if (POW2(dist / 4) < p_from.Dist2(p_to)) {
                                    m_Environment.AddToList(cannon);
                                }
                                else {
                                    m_Environment.AddIgnore(cannon);
                                }
                            }
                            else
                                m_Environment.AddIgnore(cannon);
                        }
                    }
                    /*                D3DXVECTOR3 rem;

                                    CMatrixMapStatic* trace_res = NULL;
                                    trace_res = g_MatrixMap->Trace(&rem, GetGeoCenter(), cannon->GetGeoCenter(),
                       TRACE_ANYOBJECT|TRACE_NONOBJECT|TRACE_OBJECTSPHERE|TRACE_SKIP_INVISIBLE, this);
                                    if((IS_TRACE_STOP_OBJECT(trace_res) && trace_res == cannon) &&
                       !m_Environment.SearchEnemy(cannon)){ m_Environment.AddToList(obj); } else { D3DXVECTOR3
                       v1=GetGeoCenter(); v1.z+=50.0f; trace_res = g_MatrixMap->Trace(&rem, v1, cannon->GetGeoCenter(),
                       TRACE_ANYOBJECT|TRACE_NONOBJECT|TRACE_OBJECTSPHERE|TRACE_SKIP_INVISIBLE, this);
                                        if((IS_TRACE_STOP_OBJECT(trace_res) && trace_res == cannon) &&
                       !m_Environment.SearchEnemy(cannon)){ m_Environment.AddToList(obj);
                                        }
                                    }*/
                }
                else {
                    DCP();
                    if (cannon->m_TargetCore != this->m_Core &&
                        dist_enemy > POW2(std::max(cannon->GetFireRadius(), m_MaxFireDist) * 1.5))
                        m_Environment.RemoveFromListSlowly(obj);
                    DCP();
                }
            }
            DCP();
            obj = obj->GetNextLogic();
            DCP();
        }
    }
    else if (type == 1) {
        DCP();

        int r = GetRegion();
        DCP();

        // Get info about enemies by radio
        obj = CMatrixMapStatic::GetFirstLogic();
        DCP();
        while (obj) {
            DCP();
            if (this != obj && obj->GetObjectType() == OBJECT_TYPE_ROBOTAI && obj->GetSide() == GetSide()) {
                DCP();
                if (obj->AsRobot()->m_GroupLogic == m_GroupLogic) {  // Если в одной группе
                    DCP();
                    CEnemy *enemie = obj->AsRobot()->m_Environment.m_FirstEnemy;
                    while (enemie) {
                        DCP();
                        if (enemie->GetEnemy()->GetSide() != GetSide()) {
                            if (!enemie->m_DelSlowly)
                                m_Environment.AddToListSlowly(enemie->GetEnemy());
                        }
                        enemie = enemie->m_NextEnemy;
                    }
                }
                else if (obj->AsRobot()->GetTeam() == GetTeam() &&
                         obj->AsRobot()->GetRegion() == r) {  // Если в одной команде и в одном регионе
                    CEnemy *enemie = obj->AsRobot()->m_Environment.m_FirstEnemy;
                    while (enemie) {
                        DCP();
                        if (enemie->GetEnemy()->GetSide() != GetSide()) {
                            if (!enemie->m_DelSlowly)
                                m_Environment.AddToListSlowly(enemie->GetEnemy());
                        }
                        enemie = enemie->m_NextEnemy;
                        DCP();
                    }
                }
                DCP();
            }
            DCP();
            obj = obj->GetNextLogic();
            DCP();
        }

        //    } else {
        //        m_Environment.RemoveAllSlowely();
    }

    /*    CMatrixGroupObject* gobj = my_group->m_FirstObject;

        while(gobj){
            if(gobj->GetObject()->GetObjectType() == OBJECT_TYPE_ROBOTAI){
                CMatrixRobotAI* bot = (CMatrixRobotAI*)gobj->GetObject();
                if(bot->m_Environment.GetEnemyCnt() > 0){
                    CEnemy* enemies = bot->m_Environment.m_FirstEnemy;
                    while(enemies){
                        if(!m_Environment.SearchEnemy(enemies->GetEnemy()))
                            m_Environment.AddToList(enemies->GetEnemy());
                        enemies = enemies->m_NextEnemy;
                    }
                }
            }
            gobj = gobj->m_NextObject;
        }*/
    // Classify all enemies
    CEnemy *enemies = m_Environment.m_FirstEnemy;
    DCP();
    while (enemies) {
        DCP();
        enemies->ClassifyEnemy(this);
        enemies = enemies->m_NextEnemy;
        DCP();
    }
    DCP();
}

std::optional<std::vector<RobotOrderState>> CMatrixRobotAI::CaptureOrders() const {
    std::vector<RobotOrderState> orders;
    orders.reserve(m_OrdersInPool);
    for (int i = 0; i < m_OrdersInPool; ++i) {
        const auto &order = m_OrdersList[i];
        const auto *target = order.m_ObjCore ? order.m_ObjCore->m_Object : nullptr;
        if (target && target->GetSimId() <= 0) return std::nullopt;
        orders.push_back({order.m_OrderType, order.m_OrderPhase, order.m_Param1, order.m_Param2, order.m_Param3,
                          order.m_Param4, target ? target->GetSimId() : 0});
    }
    return orders;
}

bool CMatrixRobotAI::RestoreOrders(std::span<const RobotOrderState> orders) {
    if (m_OrdersInPool != 0 || orders.size() > MAX_ORDERS) return false;
    CMatrixMapStatic *targets[MAX_ORDERS]{};
    for (std::size_t i = 0; i < orders.size(); ++i) {
        const auto &order = orders[i];
        if (order.type < ROT_EMPTY_ORDER || order.type > ROT_STOP_CAPTURE ||
            order.phase < ROP_EMPTY_PHASE || order.phase > ROP_GETING_LOST ||
            !std::isfinite(order.x) || !std::isfinite(order.y) || !std::isfinite(order.z) || order.target_sim_id < 0)
            return false;
        if (order.target_sim_id != 0) {
            targets[i] = Commands::find(order.target_sim_id);
            const bool capture = order.type == ROT_CAPTURE_FACTORY || order.type == ROT_STOP_CAPTURE;
            if (!targets[i] || !capture || !targets[i]->IsBuilding()) return false;
        }
    }
    for (std::size_t i = 0; i < orders.size(); ++i) {
        const auto &order = orders[i];
        auto &slot = m_OrdersList[i];
        slot.SetOrder(order.type, order.x, order.y, order.z, order.extra);
        slot.SetPhase(order.phase);
        if (targets[i]) slot.m_ObjCore = targets[i]->GetCore(DEBUG_CALL_INFO);
    }
    m_OrdersInPool = static_cast<int>(orders.size());
    return true;
}

std::optional<BattleSnapshot::RobotAssembly> CMatrixRobotAI::CaptureAssembly(bool wreck_model) const {
    using namespace BattleSnapshot;
    if (m_UnitCnt <= 0 || m_UnitCnt > MR_MAXUNIT || wreck_model != (m_CurrState == ROBOT_DIP))
        return std::nullopt;
    RobotAssembly assembly{m_Side, m_Team, m_GroupLogic,
                           static_cast<std::uint32_t>(wreck_model ? ROBOT_FALLING : m_CurrState),
                           m_ObjectState & robot_assembly_flags, wreck_model ? 0.0f : m_HitPoint, m_HitPointMax, m_SelfRepair,
                           {m_PosX, m_PosY}, m_Forward, m_HullForward, {}};
    assembly.parts.reserve(m_UnitCnt);
    for (int i = 0; i < m_UnitCnt; ++i) {
        const auto &unit = m_Unit[i];
        RobotPart part{unit.m_Type, wreck_model ? unit.u1.s2.m_Kind : unit.u1.s1.m_Kind, 0, 0, 0};
        if (wreck_model) {
            part.slot = unit.u1.s2.m_Slot;
            part.mount = unit.u1.s2.m_LinkMatrix;
            part.inverted = unit.u1.s2.m_Invert;
        }
        else if (unit.m_Type == MRT_WEAPON) {
            part.slot = unit.u1.s1.m_Slot;
            part.mount = unit.u1.s1.m_LinkMatrix;
            part.inverted = unit.u1.s1.m_Invert != 0;
        }
        assembly.parts.push_back(part);
    }
    if (!valid_robot_assembly(assembly)) return std::nullopt;
    return assembly;
}

CMatrixRobotAI *CMatrixRobotAI::RecreateAssembly(const BattleSnapshot::RobotAssembly &assembly) {
    using namespace BattleSnapshot;
    if (!g_MatrixMap || !valid_robot_assembly(assembly)) return nullptr;
    const auto &map = *g_MatrixMap;
    const auto &p = assembly.position;
    const bool airborne = assembly.state == ROBOT_CARRYING || assembly.state == ROBOT_FALLING;
    if (airborne ? (std::abs(p.x) > 1000000 || std::abs(p.y) > 1000000) :
        (p.x < 0 || p.y < 0 || p.x >= map.m_SizeMove.x * GLOBAL_SCALE_MOVE || p.y >= map.m_SizeMove.y * GLOBAL_SCALE_MOVE))
        return nullptr;
    const auto sides = std::span(map.m_Side, map.m_SideCnt);
    if (assembly.side != 0 && std::none_of(sides.begin(), sides.end(), [&](const auto &side) {
            return side.m_Id == assembly.side;
        }))
        return nullptr;

    // The logical constructor slot and the physical attachment can differ.
    // Validate the captured attachment against the loaded hull before using it.
    if (assembly.parts.size() > 2) {
        const auto &mounts = map.m_RobotWeaponMatrix[assembly.parts[1].kind - 1];
        if (mounts.cnt < 0 || mounts.cnt > ROBOT_WEAPONS_PER_ROBOT_CNT) return nullptr;
        unsigned used = 0;
        for (const auto &part : assembly.parts) {
            if (part.type != MRT_WEAPON) continue;
            int i = 0;
            for (; i < mounts.cnt; ++i) {
                const auto &mount = mounts.list[i];
                if (mount.id == part.mount && (mount.access_invert & (1u << (part.kind - 1))) &&
                    ((mount.access_invert >> 31) != 0) == (part.inverted != 0))
                    break;
            }
            if (i == mounts.cnt || (used & (1u << i))) return nullptr;
            used |= 1u << i;
        }
    }

    auto *robot = HNew(g_MatrixHeap) CMatrixRobotAI;
    robot->SetBase(nullptr);
    for (const auto &part : assembly.parts) {
        const int i = robot->m_UnitCnt;
        robot->UnitInsert(i, static_cast<ERobotUnitType>(part.type), static_cast<ERobotUnitKind>(part.kind));
        if (part.type == MRT_WEAPON) {
            auto &unit = robot->m_Unit[i].u1.s1;
            unit.m_LinkMatrix = part.mount;
            unit.m_Slot = part.slot;
            unit.m_Invert = part.inverted;
        }
    }
    robot->m_Side = assembly.side;
    robot->SetTeam(assembly.team);
    robot->SetGroupLogic(assembly.logic_group);
    // A staged robot has no carrier until both objects are registered and their IDs are assigned.
    robot->m_CurrState = assembly.state == ROBOT_CARRYING ? ROBOT_FALLING : static_cast<ERobotState>(assembly.state);
    robot->m_ObjectState |= assembly.flags;
    robot->m_PosX = p.x;
    robot->m_PosY = p.y;
    robot->m_Forward = assembly.forward;
    robot->m_HullForward = assembly.hull_forward;
    robot->m_ShadowType = g_Config.m_RobotShadow;
    robot->RobotWeaponInit();
    robot->CalcRobotMass();
    robot->InitMaxHitpoint(assembly.max_hit_points);
    robot->m_HitPoint = assembly.hit_points;
    robot->m_SelfRepair = assembly.self_repair;
    robot->MapPosCalc();
    robot->RNeed(MR_Graph);
    GetConstructionName(robot);
    return robot;
}

std::optional<BattleSnapshot::RobotWreck> CMatrixRobotAI::CaptureWreck() const {
    using namespace BattleSnapshot;
    auto model = CaptureAssembly(true);
    if (!model) return std::nullopt;
    auto *base = GetBase();
    if (base && (!base->InLT() || base->GetSimId() <= 0)) return std::nullopt;
    WreckState wreck{base ? base->GetSimId() : 0, base ? m_TimeWithBase : 0, m_ObjectState & wreck_flags,
                     GetAblazeTTL(), GetShortedTTL(), m_HitPoint, m_HitPointMax, GetRadius(),
                     GetGeoCenter(), m_Core->m_Matrix, {}};
    for (int i = 0; i < m_UnitCnt; ++i) {
        const auto &unit = m_Unit[i];
        if (!unit.m_Graph) return std::nullopt;
        auto fragment = capture_fragment(*unit.m_Graph, unit.m_Matrix, unit.u1.s2.m_TTL);
        if (fragment.ttl > 0) {
            fragment.position = unit.u1.s2.m_Pos;
            fragment.velocity = unit.u1.s2.m_Velocity;
            fragment.rotation = D3DXVECTOR3(unit.u1.s2.m_dp, unit.u1.s2.m_dr, unit.u1.s2.m_dy);
        }
        wreck.fragments.push_back(fragment);
    }
    if (!valid_wreck(wreck, MR_MAXUNIT)) return std::nullopt;
    return RobotWreck{std::move(*model), std::move(wreck)};
}

CMatrixRobotAI *CMatrixRobotAI::RecreateWreck(const BattleSnapshot::RobotWreck &state) {
    using namespace BattleSnapshot;
    const auto &wreck = state.wreck;
    if (state.model.state != ROBOT_FALLING || state.model.hit_points != 0 ||
        state.model.parts.size() != wreck.fragments.size() || !valid_wreck(wreck, MR_MAXUNIT))
        return nullptr;
    const auto destroy = [](CMatrixRobotAI *robot) { HDelete(CMatrixRobotAI, robot, g_MatrixHeap); };
    std::unique_ptr<CMatrixRobotAI, decltype(destroy)> robot(RecreateAssembly(state.model), destroy);
    if (!robot) return nullptr;
    for (int i = 0; i < robot->m_UnitCnt; ++i) {
        auto *graph = robot->m_Unit[i].m_Graph;
        if (!graph || !valid_fragment_model(wreck.fragments[i], *graph)) return nullptr;
    }
    if (!D3DXMatrixInverse(&robot->m_Core->m_IMatrix, nullptr, &wreck.matrix)) return nullptr;
    robot->m_ShadowType = SHADOW_OFF;
    for (int i = 0; i < robot->m_WeaponsCnt; ++i) {
        if (robot->m_Weapons[i].IsEffectPresent()) robot->m_Weapons[i].Release();
    }
    robot->m_WeaponsCnt = 0;
    if (robot->m_Unit[0].u1.s1.m_Kind == RUK_CHASSIS_ANTIGRAVITY) {
        robot->m_ChassisData.u1.s1.m_LStream->Release();
        robot->m_ChassisData.u1.s1.m_RStream->Release();
    }
    robot->m_CurrState = ROBOT_DIP;
    for (int i = 0; i < robot->m_UnitCnt; ++i) {
        auto &unit = robot->m_Unit[i];
        const auto &fragment = wreck.fragments[i];
        unit.PrepareForDIP();
        unit.u1.s2.m_Pos = fragment.position;
        unit.u1.s2.m_Velocity = fragment.velocity;
        unit.u1.s2.m_TTL = fragment.ttl;
        unit.u1.s2.m_dp = fragment.rotation.x;
        unit.u1.s2.m_dr = fragment.rotation.y;
        unit.u1.s2.m_dy = fragment.rotation.z;
        restore_fragment_model(fragment, *unit.m_Graph, unit.m_Matrix);
    }
    robot->m_Core->m_Matrix = wreck.matrix;
    robot->m_Core->m_GeoCenter = wreck.center;
    robot->m_Core->m_Radius = wreck.radius;
    robot->m_ObjectState = (robot->m_ObjectState & ~wreck_flags) | wreck.flags;
    robot->InitMaxHitpoint(wreck.max_health);
    robot->m_HitPoint = wreck.health;
    robot->SetAblazeTTL(wreck.ablaze_ms);
    robot->SetShortedTTL(wreck.shorted_ms);
    return robot.release();
}

std::optional<BattleSnapshot::RobotCombat> CMatrixRobotAI::CaptureCombat() const {
    using namespace BattleSnapshot;
    if (!IsLiveRobot() || m_WeaponsCnt < 0 || m_WeaponsCnt > MAX_WEAPON_CNT)
        return std::nullopt;
    RobotCombat state{{m_HitPoint, m_HitPointMax, m_ObjectState & damage_status_flags,
                       GetAblazeTTL(), GetShortedTTL(), IsAblaze() ? m_NextTimeAblaze : 0,
                       IsShorted() ? m_NextTimeShorted : 0, m_LastDelayDamageSide},
                      m_WeaponDir, m_Strength, static_cast<int>(m_PrevTurnSign), static_cast<int>(m_HullRotCnt), {}, {}};
    state.weapons.reserve(m_WeaponsCnt);
    for (int i = 0; i < m_WeaponsCnt; ++i) {
        const auto &weapon = m_Weapons[i];
        BotWeaponState saved{{}, weapon.m_Heat, weapon.m_HeatPeriod, weapon.m_CoolDownPeriod,
                             weapon.m_HeatMod, weapon.m_CoolDownMod, weapon.m_On != 0};
        if (!weapon.m_Weapon || !weapon.m_Weapon->CaptureTiming(saved.timing)) return std::nullopt;
        state.weapons.push_back(saved);
    }
    for (int i = 0; i < m_CaptureCandidatesCnt; ++i) {
        const auto &candidate = m_CaptureCandidates[i];
        auto *building = candidate.bcore ? candidate.bcore->m_Object : nullptr;
        if (building && (!building->IsBuilding() || !building->InLT() || building->GetSimId() <= 0))
            return std::nullopt;
        state.capture_candidates.push_back({building ? building->GetSimId() : 0, candidate.tbc});
    }
    if (!valid_robot_combat(state)) return std::nullopt;
    return state;
}

bool CMatrixRobotAI::RestoreCombat(const BattleSnapshot::RobotCombat &state) {
    using namespace BattleSnapshot;
    if (!IsLiveRobot() || !valid_robot_combat(state) || state.weapons.size() != static_cast<std::size_t>(m_WeaponsCnt))
        return false;
    for (std::size_t i = 0; i < state.weapons.size(); ++i)
        if (!m_Weapons[i].m_Weapon || !m_Weapons[i].m_Weapon->CanRestoreTiming(state.weapons[i].timing))
            return false;
    std::array<CMatrixBuilding *, MAX_CAPTURE_CANDIDATES> candidates{};
    for (std::size_t i = 0; i < state.capture_candidates.size(); ++i) {
        const int id = state.capture_candidates[i].building;
        if (!id) continue;
        auto *building = Commands::find(id);
        if (!building || !building->IsBuilding()) return false;
        candidates[i] = building->AsBuilding();
    }

    const auto &status = state.damage;
    InitMaxHitpoint(status.max_health);
    m_HitPoint = status.health;
    m_ObjectState = (m_ObjectState & ~damage_status_flags) | status.flags;
    SetAblazeTTL(status.ablaze_ms);
    SetShortedTTL(status.shorted_ms);
    m_NextTimeAblaze = status.next_ablaze;
    m_NextTimeShorted = status.next_shorted;
    m_LastDelayDamageSide = status.credited_side;
    m_WeaponDir = state.aim;
    m_Strength = state.strength;
    m_PrevTurnSign = state.turn_sign;
    m_HullRotCnt = state.hull_turn_ticks;
    for (std::size_t i = 0; i < state.weapons.size(); ++i) {
        const auto &saved = state.weapons[i];
        auto &weapon = m_Weapons[i];
        weapon.m_Heat = saved.heat;
        weapon.m_HeatPeriod = saved.heat_ms;
        weapon.m_CoolDownPeriod = saved.cooling_ms;
        weapon.m_HeatMod = saved.heat_gain;
        weapon.m_CoolDownMod = saved.cooling_loss;
        weapon.m_On = saved.enabled;
        weapon.m_Weapon->RestoreTiming(saved.timing);
    }
    ClearCaptureCandidates();
    for (std::size_t i = 0; i < state.capture_candidates.size(); ++i) {
        auto *building = candidates[i];
        m_CaptureCandidates[m_CaptureCandidatesCnt++] = {
            building ? building->GetCore(DEBUG_CALL_INFO) : nullptr, state.capture_candidates[i].time_left};
    }
    return true;
}

RobotMotionState CMatrixRobotAI::CaptureMotion() const {
    RobotMotionState motion{
        {m_MapX, m_MapY}, {m_DesX, m_DesY}, m_ZoneCur, m_ZoneDes, m_ZonePathNext, {},
        m_MovePathCur, {m_MovePath, m_MovePath + m_MovePathCnt}, m_MovePathDist, m_MovePathDistFollow,
        m_MoveTestPos, m_MoveTestChange, {m_PosX, m_PosY}, m_Forward, m_Velocity, m_CollAvoid,
        m_Speed, m_GroupSpeed, m_ColSpeed, m_SyncMul, m_Cols, m_ColsWeight, m_ColsWeight2
    };
    if (m_ZonePath && m_ZonePathCnt > 0) motion.zones.assign(m_ZonePath, m_ZonePath + m_ZonePathCnt);
    return motion;
}

bool CMatrixRobotAI::CaptureAirState(BattleSnapshot::RobotAirState &state) const {
    const bool carried = m_CurrState == ROBOT_CARRYING;
    if (!carried && m_CurrState != ROBOT_FALLING) return false;
    if (carried && (!m_CargoFlyer || m_CargoFlyer->GetCarryingRobot() != this || m_CargoFlyer->GetSimId() <= 0))
        return false;
    state = {carried ? m_CargoFlyer->GetSimId() : 0, m_Core->m_Matrix, m_Core->m_GeoCenter,
             m_Core->m_Radius, m_FallingSpeed};
    return BattleSnapshot::valid_robot_air(state);
}

bool CMatrixRobotAI::RestoreAirState(const BattleSnapshot::RobotAirState &state, CMatrixFlyer *carrier) {
    const bool carried = m_CurrState == ROBOT_CARRYING;
    if ((!carried && m_CurrState != ROBOT_FALLING) || !BattleSnapshot::valid_robot_air(state) ||
        carried != (carrier != nullptr) || state.carrier != (carrier ? carrier->GetSimId() : 0) ||
        (carrier && carrier->GetCarryingRobot() != this)) return false;
    if (carried) {
        m_CargoFlyer = carrier;
        UnjoinGroup();
    }
    m_Core->m_Matrix = state.matrix;
    m_FallingSpeed = state.falling_speed;
    if (!carried) JoinToGroup();
    m_Core->m_GeoCenter = state.center;
    m_Core->m_Radius = state.radius;
    return true;
}

bool CMatrixRobotAI::RestoreMotion(const RobotMotionState &motion) {
    const int zone_count = g_MatrixMap->m_RN.m_ZoneCnt;
    const auto &size = g_MatrixMap->m_SizeMove;
    const auto in_map = [&](const CPoint &point) {
        return point.x >= 0 && point.x < size.x && point.y >= 0 && point.y < size.y;
    };
    const auto in_zones = [&](int zone) { return zone >= 0 && zone < zone_count; };
    if (zone_count < 0 || motion.zones.size() > static_cast<std::size_t>(zone_count) ||
        motion.waypoints.size() > MatrixPathMoveMax)
        return false;
    const int zones = static_cast<int>(motion.zones.size());
    const int waypoints = static_cast<int>(motion.waypoints.size());
    if (!in_map(motion.cell) || !in_map(motion.destination) ||
        (motion.current_zone != -1 && !in_zones(motion.current_zone)) ||
        (motion.destination_zone != -1 && !in_zones(motion.destination_zone)) ||
        motion.next_zone_index < -1 || motion.next_zone_index - 1 > zone_count ||
        (zones > 0 && (motion.next_zone_index < 1 || motion.next_zone_index > zones)) ||
        motion.waypoint_index < 0 ||
        (waypoints == 0 ? motion.waypoint_index != 0 : motion.waypoint_index >= waypoints - 1) ||
        !std::all_of(motion.zones.begin(), motion.zones.end(), in_zones) ||
        !std::all_of(motion.waypoints.begin(), motion.waypoints.end(), in_map) ||
        motion.last_progress_time < 0 || motion.last_progress_time > g_MatrixMap->GetTime())
        return false;
    for (float value : {motion.path_length, motion.path_progress, motion.last_progress_position.x,
                        motion.last_progress_position.y, motion.position.x, motion.position.y,
                        motion.forward.x, motion.forward.y, motion.forward.z, motion.velocity.x,
                        motion.velocity.y, motion.velocity.z, motion.avoidance.x, motion.avoidance.y,
                        motion.avoidance.z, motion.speed, motion.group_speed, motion.collision_speed, motion.step_scale})
        if (!std::isfinite(value)) return false;
    const bool airborne = m_CurrState == ROBOT_CARRYING || m_CurrState == ROBOT_FALLING;
    if (motion.path_length < 0 || motion.path_progress < 0 || (airborne ?
        (std::abs(motion.position.x) > 1000000 || std::abs(motion.position.y) > 1000000) :
        (motion.position.x < 0 || motion.position.x >= size.x * GLOBAL_SCALE_MOVE ||
         motion.position.y < 0 || motion.position.y >= size.y * GLOBAL_SCALE_MOVE)))
        return false;

    if (zones > 0 && !m_ZonePath)
        m_ZonePath = static_cast<int *>(HAlloc(zone_count * sizeof(int), g_MatrixHeap));
    if (zones > 0) std::copy(motion.zones.begin(), motion.zones.end(), m_ZonePath);
    std::copy(motion.waypoints.begin(), motion.waypoints.end(), m_MovePath);
    m_MapX = motion.cell.x;
    m_MapY = motion.cell.y;
    m_DesX = motion.destination.x;
    m_DesY = motion.destination.y;
    m_ZoneCur = motion.current_zone;
    m_ZoneDes = motion.destination_zone;
    m_ZonePathNext = motion.next_zone_index;
    m_ZonePathCnt = zones;
    m_MovePathCur = motion.waypoint_index;
    m_MovePathCnt = waypoints;
    m_MovePathDist = motion.path_length;
    m_MovePathDistFollow = motion.path_progress;
    m_MoveTestPos = motion.last_progress_position;
    m_MoveTestChange = motion.last_progress_time;
    m_PosX = motion.position.x;
    m_PosY = motion.position.y;
    m_Forward = motion.forward;
    m_Velocity = motion.velocity;
    m_CollAvoid = motion.avoidance;
    m_Speed = motion.speed;
    m_GroupSpeed = motion.group_speed;
    m_ColSpeed = motion.collision_speed;
    m_SyncMul = motion.step_scale;
    m_Cols = motion.collisions;
    m_ColsWeight = motion.collision_weight;
    m_ColsWeight2 = motion.collision_weight_2;
    // Discard the bounds calculated at the replacement robot's spawn.
    m_CalcBoundsLastTime = g_MatrixMap->GetTime() - 101;
    RChange(MR_Matrix | MR_Rotate | MR_Pos | MR_ShadowStencil | MR_ShadowProjGeom | MR_ShadowProjTex);
    if (!airborne) JoinToGroup();
    return true;
}

SOrder *CMatrixRobotAI::AllocPlaceForOrderOnTop(void) {
    if (m_OrdersInPool >= MAX_ORDERS)
        return NULL;

    if (GetBase() && !FLAG(m_ObjectState, ROBOT_FLAG_DISABLE_MANUAL)) {
        // base capturing
        GetBase()->Close();
        SetBase(NULL);
    }

    if (m_OrdersInPool > 0) {
        MoveMemory(&m_OrdersList[1], &m_OrdersList[0], sizeof(SOrder) * m_OrdersInPool);
    }
    m_OrdersInPool++;
    return m_OrdersList;
}

// void CMatrixRobotAI::AddOrderToEnd(const SOrder &order)
//{
//    if(m_OrdersInPool > 0){
//        MoveMemory(&m_OrdersList[0], &m_OrdersList[1], sizeof(SOrder) * m_OrdersInPool-1);
//    }
//    m_OrdersList[m_OrdersInPool-1] = order;
//    m_OrdersInPool++;
//
//}

void CMatrixRobotAI::RemoveOrder(int pos) {
    if (pos < 0 || pos >= m_OrdersInPool)
        return;
    m_OrdersList[pos].Release();

    --m_OrdersInPool;
    memcpy(m_OrdersList + pos, m_OrdersList + pos + 1, sizeof(SOrder) * (m_OrdersInPool - pos));
}

void CMatrixRobotAI::RemoveOrder(OrderType order) {
    for (int i = 0; i < m_OrdersInPool;) {
        if (m_OrdersList[i].GetOrderType() == order) {
            RemoveOrder(i);
            continue;
        }
        ++i;
    }
}

void CMatrixRobotAI::ProcessOrdersList() {
    if (m_OrdersInPool <= 1)
        return;

    SOrder tmp_order;
    tmp_order = m_OrdersList[0];

    MoveMemory(&m_OrdersList[0], &m_OrdersList[1], sizeof(SOrder) * m_OrdersInPool - 1);

    m_OrdersList[m_OrdersInPool - 1] = tmp_order;
}

bool CMatrixRobotAI::HaveBomb(void) const {
    for (int nC = 0; nC < m_WeaponsCnt; ++nC) {
        if (m_Weapons[nC].IsEffectPresent() && m_Weapons[nC].GetWeaponType() == WEAPON_BIGBOOM)
            return true;
    }
    return false;
}

void CMatrixRobotAI::MoveTo(int mx, int my) {
    // Repeated AI orders can otherwise spend every tick rebuilding the same path
    // without ever reaching MoveByMovePath. Only reuse a live, ordinary move.
    if (Mods::switches().path_recovery && m_OrdersInPool == 1 && m_MovePathCnt >= 2 &&
        m_OrdersList[0].GetOrderType() == ROT_MOVE_TO &&
        m_OrdersList[0].GetOrderPhase() == ROP_EMPTY_PHASE && m_DesX == mx && m_DesY == my &&
        !g_MatrixMap->IsHumanControlled(GetSide()))
        return;

    // if(this == g_MatrixMap->GetPlayerSide()->GetArcadedObject()){
    //    ASSERT(1);
    //}

    DTRACE();

    RemoveOrder(ROT_MOVE_TO);
    RemoveOrder(ROT_MOVE_TO_BACK);
    RemoveOrder(ROT_STOP_MOVE);

    SOrder *order = AllocPlaceForOrderOnTop();
    if (order == NULL)
        return;

    order->SetOrder(ROT_MOVE_TO, (float)mx, (float)my, 0, 0);

    m_ZoneDes = -1;
    m_ZonePathCnt = 0;
    m_ZonePathNext = -1;
    // m_ZoneNear = -1;
    m_MovePathCnt = 0;
    m_MovePathCur = 0;
    m_DesX = mx;
    m_DesY = my;

#if (defined _DEBUG) && !(defined _RELDEBUG)
    if (m_DesX < 0 || m_DesX >= g_MatrixMap->m_SizeMove.x)
        debugbreak();
    if (m_DesY < 0 || m_DesY >= g_MatrixMap->m_SizeMove.y)
        debugbreak();
#endif
}

void CMatrixRobotAI::MoveToBack(int mx, int my) {
    DTRACE();

    RemoveOrder(ROT_MOVE_TO);
    RemoveOrder(ROT_MOVE_TO_BACK);
    RemoveOrder(ROT_STOP_MOVE);

    SOrder *order = AllocPlaceForOrderOnTop();
    if (order == NULL)
        return;
    order->SetOrder(ROT_MOVE_TO_BACK, (float)mx, (float)my, 0, 0);

    m_ZoneDes = -1;
    m_ZonePathCnt = 0;
    m_ZonePathNext = -1;
    // m_ZoneNear = -1;
    m_MovePathCnt = 0;
    m_MovePathCur = 0;
    m_DesX = mx;
    m_DesY = my;

#if (defined _DEBUG) && !(defined _RELDEBUG)
    if (m_DesX < 0 || m_DesX >= g_MatrixMap->m_SizeMove.x)
        debugbreak();
    if (m_DesY < 0 || m_DesY >= g_MatrixMap->m_SizeMove.y)
        debugbreak();
#endif
}

void CMatrixRobotAI::MoveReturn(int mx, int my) {
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_MOVE_RETURN) {
            m_OrdersList[cnt].SetOrder(ROT_MOVE_TO, (float)mx, (float)my, 0, 0);
            return;
        }
    }
    SOrder *order = AllocPlaceForOrderOnTop();
    if (order == NULL)
        return;
    order->SetOrder(ROT_MOVE_RETURN, (float)mx, (float)my, 0, 0);
}

void CMatrixRobotAI::MoveToHigh(int mx, int my) {
    DTRACE();

    // if (FindOrderLikeThat(ROT_CAPTURE_FACTORY, ROP_CAPTURE_IN_POSITION) || FindOrderLikeThat(ROT_CAPTURE_FACTORY,
    // ROP_CAPTURE_SETTING_UP))
    //{
    //    return;
    //}

    StopCapture();
    RemoveOrder(ROT_MOVE_RETURN);
    MoveTo(mx, my);
}

void CMatrixRobotAI::StopMoving(void) {
    DTRACE();

    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_MOVE_TO || m_OrdersList[cnt].GetOrderType() == ROT_MOVE_TO_BACK) {
            m_OrdersList[cnt].SetOrder(ROT_STOP_MOVE, 0, 0, 0, 0);
        }
    }
    m_ZoneDes = -1;
    m_ZonePathCnt = 0;
    m_ZonePathNext = -1;
    // m_ZoneNear = -1;
    m_MovePathCnt = 0;
    m_MovePathCur = 0;

    // LowLevelStop();
}

void CMatrixRobotAI::Fire(const D3DXVECTOR3 &fire_pos, int type) {
    DTRACE();

    RemoveOrder(ROT_FIRE);
    SOrder *order = AllocPlaceForOrderOnTop();
    if (order == NULL)
        return;
    order->SetOrder(ROT_FIRE, fire_pos.x, fire_pos.y, fire_pos.z, type);
}

void CMatrixRobotAI::StopFire(void) {
    DTRACE();
    // m_FireTarget = NULL;
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_FIRE) {
            m_OrdersList[cnt].SetOrder(ROT_STOP_FIRE, 0, 0, 0);
        }
    }
}

void CMatrixRobotAI::BigBoom(int nc) {
    if (nc < 0) {
        for (nc = 0; nc < m_WeaponsCnt; ++nc) {
            if (m_Weapons[nc].IsEffectPresent() && m_Weapons[nc].GetWeaponType() == WEAPON_BIGBOOM)
                break;
        }
        if (nc >= m_WeaponsCnt)
            return;
    }
    if (nc >= 0) {
        if (SimLab::active())
            SimLab::note(std::format("bomb side={} pos={:08x},{:08x} geo={:08x},{:08x},{:08x} radius={:08x}", GetSide(),
                                     std::bit_cast<uint32_t>(m_PosX), std::bit_cast<uint32_t>(m_PosY),
                                     std::bit_cast<uint32_t>(GetGeoCenter().x), std::bit_cast<uint32_t>(GetGeoCenter().y),
                                     std::bit_cast<uint32_t>(GetGeoCenter().z),
                                     std::bit_cast<uint32_t>(m_Weapons[nc].GetWeaponDist())));
        m_Weapons[nc].Modify(GetGeoCenter(), D3DXVECTOR3(m_PosX, m_PosY, 0), m_Velocity * (1.0f / LOGIC_TAKT_PERIOD));
        m_Weapons[nc].FireBegin(m_Velocity * (1.0f / LOGIC_TAKT_PERIOD), this);
        m_Weapons[nc].Takt(1);
    }

    MustDie();
}

struct SSeekCaptureMeB {
    CMatrixBuilding *b;
    CMatrixRobotAI *r;
    float dist2;
};

void CMatrixRobotAI::CaptureFactory(CMatrixBuilding *factory) {
    DTRACE();

    if (Mods::switches().factory_ring && !factory->IsBase()) {
        // On the pad the capture phase starts without issuing a replacement MoveTo.
        RemoveOrder(ROT_MOVE_RETURN);
        StopMoving();
    }
    RemoveOrder(ROT_CAPTURE_FACTORY);

    SOrder *capture_order = AllocPlaceForOrderOnTop();
    if (capture_order == NULL)
        return;
    capture_order->SetOrder(ROT_CAPTURE_FACTORY, factory);
}

CMatrixBuilding *CMatrixRobotAI::GetCaptureFactory(void) {
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_CAPTURE_FACTORY) {
            return (CMatrixBuilding *)m_OrdersList[cnt].GetStatic();
        }
    }
    return NULL;
}

void CMatrixRobotAI::StopCapture(void) {
    DTRACE();

    //#ifdef _DEBUG
    //    if (FindOrderLikeThat(ROT_CAPTURE_FACTORY, ROP_CAPTURE_IN_POSITION) || FindOrderLikeThat(ROT_CAPTURE_FACTORY,
    //    ROP_CAPTURE_SETTING_UP))
    //    {
    //        _asm int 3
    //    }
    //#endif

    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_CAPTURE_FACTORY) {
            m_OrdersList[cnt].Release();
            CMatrixMapStatic *ms = m_OrdersList[cnt].GetStatic();
            m_OrdersList[cnt].SetOrder(ROT_STOP_CAPTURE, ms);
        }
        else if (m_OrdersList[cnt].GetOrderType() == ROT_MOVE_TO &&
                 m_OrdersList[cnt].GetOrderPhase() == ROP_CAPTURE_MOVING) {
            m_OrdersList[cnt].Release();
            m_OrdersList[cnt].SetOrder(ROT_STOP_MOVE, 0, 0, 0, 0);
        }
    }
}

void CMatrixRobotAI::TaktCaptureCandidate(int ms) {
    DTRACE();

    CMatrixBuilding *bc = NULL;

    for (int i = 0; i < m_CaptureCandidatesCnt;) {
        m_CaptureCandidates[i].tbc -= ms;
        if (m_CaptureCandidates[i].tbc < 0) {
            auto *core = m_CaptureCandidates[i].bcore;
            auto *b = core && core->m_Object ? core->m_Object->AsBuilding() : nullptr;
            if (b != NULL && b->m_Side != m_Side) {
                if (b->m_Capturer == NULL) {
                    if (bc) {
                        if (bc->m_TurretsHave > b->m_TurretsHave)
                            bc = b;
                        else if (bc->m_TurretsHave == b->m_TurretsHave) {
                            if (b->m_Side == 0)
                                bc = b;  // neutral buildings are more prioritized
                        }
                    }
                    else {
                        bc = b;
                    }
                }
            }
            else {
                if (core) core->Release();
                m_CaptureCandidates[i] = m_CaptureCandidates[--m_CaptureCandidatesCnt];
                continue;
            }
        }
        ++i;
    }

    if (bc != NULL) {
        CaptureFactory(bc);
        ClearCaptureCandidates();
    }
}

void CMatrixRobotAI::ClearCaptureCandidates(void) {
    DTRACE();
    for (int i = 0; i < m_CaptureCandidatesCnt; ++i)
        if (auto *core = m_CaptureCandidates[i].bcore) core->Release();
    m_CaptureCandidatesCnt = 0;
}

void CMatrixRobotAI::AddCaptureCandidate(CMatrixBuilding *b) {
    DTRACE();

    if (FindOrderLikeThat(ROT_CAPTURE_FACTORY))
        return;

    MarkCaptureInformed();

    if (m_CaptureCandidatesCnt >= MAX_CAPTURE_CANDIDATES)
        return;

    int i;
    for (i = 0; i < m_CaptureCandidatesCnt; ++i) {
        if (auto *core = m_CaptureCandidates[i].bcore; core && core->m_Object == b)
            return;
    }
    m_CaptureCandidates[i].bcore = b->GetCore(DEBUG_CALL_INFO);
    m_CaptureCandidates[i].tbc = g_MatrixMap->Rnd(100, 5000);
    ++m_CaptureCandidatesCnt;
}

void CMatrixRobotAI::RemoveCaptureCandidate(CMatrixBuilding *b) {
    DTRACE();
    for (int i = 0; i < m_CaptureCandidatesCnt; ++i) {
        if (auto *core = m_CaptureCandidates[i].bcore; core && core->m_Object == b) {
            core->Release();
            m_CaptureCandidates[i] = m_CaptureCandidates[--m_CaptureCandidatesCnt];
            return;
        }
    }
}

bool CMatrixRobotAI::FindOrder(OrderType findOrder, CMatrixMapStatic *obj) {
    DTRACE();
    void *param = NULL;
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == findOrder && m_OrdersList[cnt].GetStatic() == obj) {
            return true;
        }
    }
    return false;
}

void CMatrixRobotAI::BreakAllOrders(void) {
    DTRACE();
    LowLevelStop();

    DCP();

    m_Environment.Reset();

    DCP();
    LowLevelStopFire();

    DCP();
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_CAPTURE_FACTORY) {
            CMatrixBuilding *factory = (CMatrixBuilding *)m_OrdersList[cnt].GetStatic();
            if (factory && factory->IsCaptured() && factory->m_Capturer == this) {
                factory->ResetCaptured();

                if (!FLAG(m_ObjectState, ROBOT_FLAG_DISABLE_MANUAL)) {
                    if (factory->IsBase() && factory->m_State != BASE_CLOSED)
                        factory->Close();
                }
                else {
                    MustDie();
                }
            }
        }
    }
    DCP();

    while (m_OrdersInPool > 0) {
        RemoveOrder(m_OrdersInPool - 1);
    }
}

bool CMatrixRobotAI::FindOrderLikeThat(OrderType order) const {
    for (int cnt = 0; cnt < m_OrdersInPool; ++cnt) {
        if (m_OrdersList[cnt].GetOrderType() == order)
            return true;
    }
    return false;
}

bool CMatrixRobotAI::FindOrderLikeThat(OrderType order, OrderPhase phase) {
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == order && m_OrdersList[cnt].GetOrderPhase() == phase)
            return true;
    }
    return false;
}

void CMatrixRobotAI::UpdateOrder_MoveTo(int mx, int my) {
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_MOVE_TO) {
            // g_MatrixMap->PlaceFindNear(m_Unit[0].u1.s1.m_Kind-1,4,mx,my);
            m_OrdersList[cnt].Release();
            m_OrdersList[cnt].SetOrder(ROT_MOVE_TO, (float)mx, (float)my, 0);
            return;
        }
    }
}

bool CMatrixRobotAI::GetMoveToCoords(CPoint &pos) {
    float f1, f2;
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_MOVE_TO) {
            m_OrdersList[cnt].GetParams(&f1, &f2, NULL);
            pos.x = Float2Int(f1);
            pos.y = Float2Int(f2);
            return true;
        }
    }
    return false;
}

bool CMatrixRobotAI::GetReturnCoords(CPoint &pos) {
    float f1, f2;
    for (int cnt = 0; cnt < m_OrdersInPool; cnt++) {
        if (m_OrdersList[cnt].GetOrderType() == ROT_MOVE_RETURN) {
            m_OrdersList[cnt].GetParams(&f1, &f2, NULL);
            pos.x = Float2Int(f1);
            pos.y = Float2Int(f2);
            return true;
        }
    }
    return false;
}

void CMatrixRobotAI::LowLevelStopFire(bool keep_repair) {
    for (int nC = 0; nC < m_WeaponsCnt; nC++) {
        if (m_Weapons[nC].IsEffectPresent() && !(keep_repair && m_Weapons[nC].GetWeaponType() == WEAPON_REPAIR)) {
            m_Weapons[nC].FireEnd();
        }
    }
}

void CMatrixRobotAI::LowLevelStop(void) {
    m_Speed = 0;
    m_Velocity = D3DXVECTOR3(0, 0, 0);
}

bool CMatrixRobotAI::FindWeapon(EWeapon type) {
    for (int nC = 0; nC < m_WeaponsCnt; ++nC) {
        if (m_Weapons[nC].IsEffectPresent() && m_Weapons[nC].GetWeaponType() == type) {
            return true;
        }
    }
    return false;
}

void CMatrixRobotAI::ReleaseMe(void) {
    DTRACE();

    UnSelect();
    BreakAllOrders();
    ClearCaptureCandidates();

    DCP();

    for (int nC = 0; nC < m_WeaponsCnt; nC++) {
        if (m_Weapons[nC].IsEffectPresent()) {
            m_Weapons[nC].FireEnd();
            m_Weapons[nC].Release();
        }
    }
    m_WeaponsCnt = 0;

    DCP();

    // Its person drove it: the side leaves it on every peer (and this client's interface comes back).
    if (CMatrixSideUnit *driver = Driver()) driver->LeaveRobot(Pilot());

    int selection = -1;  // the player's, for the log below
    if (GetSide() == PLAYER_SIDE) {
        CMatrixSideUnit *ps = g_MatrixMap->GetPlayerSide();
        selection = int(ps->m_CurrSel);

        ps->RemoveFromSelection(this);

        int pos = 0;

        if (ps->IsArcadeMode() && this == ps->GetArcadedObject() && g_IFaceList) {
            CInterface *ifs = g_IFaceList->m_First;
            while (ifs) {
                if (ifs->m_strName == IF_MAIN) {
                    ifs->m_xPos = float(g_ScreenX - (1024 - 447));
                    ifs->ReCalcElementsPos();
                    break;
                }
                ifs = ifs->m_NextInterface;
            }
        }
        if (ps->GetCurGroup()) {
            CMatrixGroupObject *go = ps->GetCurGroup()->m_FirstObject;
            while (go) {
                pos++;
                if (go->GetObject() == this) {
                    break;
                }
                go = go->m_NextObject;
            }

            if (ps->GetCurGroup()->FindObject(this)) {
                ps->GetCurGroup()->RemoveObject(this);
                if (!ps->GetCurGroup()->GetObjectsCnt()) {
                    ps->PLDropAllActions();
                }
            }
        }

        if (ps->GetCurSelNum() == pos) {
            pos = 0;
        }
        else {
            pos = -1;
        }

        DeleteProgressBarClone(PBC_CLONE1);
        DeleteProgressBarClone(PBC_CLONE2);
        if (g_IFaceList) {
            g_IFaceList->DeleteProgressBars(this);
            if (ps->m_CurrSel == GROUP_SELECTED) {
                g_IFaceList->CreateGroupIcons();
            }
            ps->SetCurSelNum(pos);
        }
    }

    CMatrixMapStatic *objects = CMatrixMapStatic::GetFirstLogic();
    while (objects) {
        if (objects->IsLiveRobot() && objects->AsRobot() != this) {
            objects->AsRobot()->m_Environment.RemoveFromList(this);
        }
        objects = objects->GetNextLogic();
    }

    m_Environment.Clear();

    if (m_CurrState == ROBOT_CARRYING) {
        Carry(NULL);
    }

    // Its pictures go: whatever of the interface still shows them goes first (a group's icons were rebuilt above
    // only while a group was the selection; an icon kept past it drew the freed texture: the X-Ray crash).
    if (g_IFaceList) {
        const int kept = g_IFaceList->ForgetTextures({m_BigTexture, m_MedTexture,
#ifdef USE_SMALL_TEXTURE_IN_ROBOT_ICON
                                                      m_SmallTexture
#endif
        });
        if (kept)
            lgr.notice("Interface: {} picture(s) of a robot that went were still shown (side {}, selection {})")(
                    kept, GetSide(), selection);
    }
    if (m_BigTexture) {
        g_Cache->Destroy(m_BigTexture);
        m_BigTexture = NULL;
    }
    if (m_MedTexture) {
        g_Cache->Destroy(m_MedTexture);
        m_MedTexture = NULL;
    }
#ifdef USE_SMALL_TEXTURE_IN_ROBOT_ICON
    if (m_SmallTexture) {
        g_Cache->Destroy(m_SmallTexture);
        m_SmallTexture = NULL;
    }
#endif

    if (m_ZonePath) {
        HFree(m_ZonePath, g_MatrixHeap);
        m_ZonePath = NULL;
    }
    // A snapshot can still visit a dying robot before it leaves the scene.
    m_ZonePathCnt = 0;
    m_ZonePathNext = -1;

    if (CMatrixSideUnit *side = Driver()) {
        side->ForgetDrivenObject(*this);
    }
}

CMatrixSideUnit *CMatrixRobotAI::Driver() const {
    return DrivingSide();
}

void CMatrixRobotAI::GetLost(const D3DXVECTOR3 &v) {
    if (IsDriven())
        return;

    D3DXVECTOR3 f1, f2;

    D3DXVec3Normalize(&f1, &m_Forward);
    D3DXVec3Normalize(&f2, &v);

    float cos1 = f1.x * f2.x + f1.y * f2.y;
    float angle = (float)acos(cos1);

    if (angle > GRAD2RAD(70)) {
        RotateRobot((D3DXVECTOR3(m_PosX, m_PosY, 0) + v));
        return;
    }

    D3DXVECTOR3 vLeft(0, 0, 0), vRight(0, 0, 0);
    float lost_len = 0, lost_param = 0, v_param = 0;

    vLeft.x = v.y;
    vLeft.y = -v.x;

    vRight = -vLeft;

    v_param = (float)g_MatrixMap->RndFloat(0, 1);
    lost_param = (float)g_MatrixMap->RndFloat(0, 1);

    D3DXVECTOR3 vLost = LERPVECTOR(v_param, vLeft, vRight);
    lost_len = LERPFLOAT(lost_param, GET_LOST_MIN, GET_LOST_MAX);

    vLost *= lost_len;
    vLost += v;

    vLost += D3DXVECTOR3(m_PosX, m_PosY, 0);
    int mx = Float2Int(vLost.x / GLOBAL_SCALE_MOVE);
    int my = Float2Int(vLost.y / GLOBAL_SCALE_MOVE);

    g_MatrixMap->PlaceFindNear(m_Unit[0].u1.s1.m_Kind - 1, 4, mx, my, this);
    if (!FindOrderLikeThat(ROT_MOVE_TO, ROP_GETING_LOST)) {
        MoveTo(mx, my);
        for (int cnt = 0; cnt < m_OrdersInPool; ++cnt) {
            if (m_OrdersList[cnt].GetOrderType() == ROT_MOVE_TO) {
                m_OrdersList[cnt].SetPhase(ROP_GETING_LOST);
                break;
            }
        }
    }
}

bool CMatrixRobotAI::SelectByGroup() {
    // UnSelect();
    RESETFLAG(m_ObjectState, ROBOT_FLAG_SARCADE);

    if ((!FLAG(m_ObjectState, ROBOT_FLAG_SGROUP) && !m_Selection) && CreateSelection()) {
        SETFLAG(m_ObjectState, ROBOT_FLAG_SGROUP);
        return true;
    }
    else if (!m_Selection) {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_SGROUP);
        return false;
    }
    return true;
}

bool CMatrixRobotAI::SelectArcade() {
    // UnSelect();
    RESETFLAG(m_ObjectState, ROBOT_FLAG_SGROUP);

    if ((!FLAG(m_ObjectState, ROBOT_FLAG_SARCADE) && !m_Selection) && CreateSelection()) {
        SETFLAG(m_ObjectState, ROBOT_FLAG_SARCADE);
        return true;
    }
    else if (!m_Selection) {
        RESETFLAG(m_ObjectState, ROBOT_FLAG_SARCADE);
        return false;
    }
    return true;
}

void CMatrixRobotAI::UnSelect() {
    KillSelection();

    RESETFLAG(m_ObjectState, ROBOT_FLAG_SGROUP);
    RESETFLAG(m_ObjectState, ROBOT_FLAG_SARCADE);
}

bool CMatrixRobotAI::CreateSelection() {
    m_Selection = (CMatrixEffectSelection *)CMatrixEffect::CreateSelection(
            D3DXVECTOR3(m_PosX, m_PosY, m_Core->m_Matrix._43 + 3 /*ROBOT_SELECTION_HEIGHT*/), ROBOT_SELECTION_SIZE);
    if (!g_MatrixMap->AddEffect(m_Selection)) {
        m_Selection = NULL;
        return false;
    }
    return true;
}

void CMatrixRobotAI::KillSelection() {
    if (m_Selection) {
        m_Selection->Kill();
        m_Selection = NULL;
    }
}

void CMatrixRobotAI::MoveSelection() {
    if (m_Selection) {
        m_Selection->SetPos(D3DXVECTOR3(m_PosX, m_PosY, m_Core->m_Matrix._43 + 3 /*ROBOT_SELECTION_HEIGHT*/));
    }
}

bool CMatrixRobotAI::IsSelected() {
    if (FLAG(m_ObjectState, ROBOT_FLAG_SGROUP) || FLAG(m_ObjectState, ROBOT_FLAG_SARCADE)) {
        return true;
    }
    return false;
}

void CMatrixRobotAI::CalcStrength()  // Расчитываем силу робота
{
    m_Strength = 0;

    for (int i = 0; i < m_WeaponsCnt; ++i) {
        switch (m_Weapons[i].GetWeaponType()) {
            case WEAPON_PLASMA:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_PLASMA];
                break;
            case WEAPON_VOLCANO:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_MACHINEGUN];
                break;
            case WEAPON_HOMING_MISSILE:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_MISSILE];
                break;
            case WEAPON_BOMB:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_MORTAR];
                break;
            case WEAPON_FLAMETHROWER:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_FLAMETHROWER];
                break;
            case WEAPON_BIGBOOM:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_BOMB];
                break;
            case WEAPON_LIGHTENING:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_ELECTRIC];
                break;
            case WEAPON_LASER:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_LASER];
                break;
            case WEAPON_GUN:
                m_Strength += g_Config.m_WeaponStrengthAI[RUK_WEAPON_CANNON];
                break;
        }
    }

    m_Strength = m_Strength * (0.4f + 0.6f * (m_HitPoint / m_HitPointMax));
}

void CMatrixRobotAI::CreateProgressBarClone(float x, float y, float width, EPBCoord clone_type) {
    m_PB.CreateClone(clone_type, x, y, width);
}

void CMatrixRobotAI::DeleteProgressBarClone(EPBCoord clone_type) {
    m_PB.KillClone(clone_type);
}

void CMatrixRobotAI::TexturesNow() {
    if (m_TexturesLater && !CMatrixMap::m_DeviceLost) CreateTextures();
}

void CMatrixRobotAI::CreateTextures() {
    // A robot made while the device is lost (a shared battle goes on then) is drawn later.
    m_TexturesLater = CMatrixMap::m_DeviceLost;
    if (m_TexturesLater) return;
    if (m_DecorTopSet)
        DecorHeadPlace(m_DecorTop);  // the Reparator's head in the picture too
    if (m_DecorHead)
        m_DecorHead->BeforeDraw();  // its buffers, before its first drawing
#ifdef USE_SMALL_TEXTURE_IN_ROBOT_ICON
    SRenderTexture rt[3];
    rt[0].ts = TEXSIZE_256;
    rt[1].ts = TEXSIZE_64;
    rt[2].ts = TEXSIZE_32;

    if (RenderToTexture(rt, 3)) {
        m_BigTexture = rt[0].tex;
        m_MedTexture = rt[1].tex;
        m_SmallTexture = rt[2].tex;
    }
    else {
        m_BigTexture = NULL;
        m_MedTexture = NULL;
        m_SmallTexture = NULL;
    }
#else
    SRenderTexture rt[2];
    rt[0].ts = TEXSIZE_256;
    rt[1].ts = TEXSIZE_64;

    if (RenderToTexture(rt, 2)) {
        m_BigTexture = rt[0].tex;
        m_MedTexture = rt[1].tex;
    }
    else {
        m_BigTexture = NULL;
        m_MedTexture = NULL;
    }
#endif
}

void CMatrixRobotAI::PlayHullSound() {
    if (m_Unit[1].u1.s1.m_Kind == RUK_ARMOR_BIREX) {
        CSound::Play(S_HULL_BIREX, GetGeoCenter(), SL_HULL);
    }
    else if (m_Unit[1].u1.s1.m_Kind == RUK_ARMOR_DIPLOID) {
        CSound::Play(S_HULL_DIPLOID, GetGeoCenter(), SL_HULL);
    }
    else if (m_Unit[1].u1.s1.m_Kind == RUK_ARMOR_PARAGON) {
        CSound::Play(S_HULL_PARAGON, GetGeoCenter(), SL_HULL);
    }
    else if (m_Unit[1].u1.s1.m_Kind == RUK_ARMOR_TRIDENT) {
        CSound::Play(S_HULL_TRIDENT, GetGeoCenter(), SL_HULL);
    }
    else if (m_Unit[1].u1.s1.m_Kind == RUK_ARMOR_FULLSTACK) {
        CSound::Play(S_HULL_FULLSTACK, GetGeoCenter(), SL_HULL);
    }
    else if (m_Unit[1].u1.s1.m_Kind == RUK_ARMOR_MONOSTACK) {
        CSound::Play(S_HULL_MONOSTACK, GetGeoCenter(), SL_HULL);
    }
}

void CMatrixRobotAI::SetWeaponToArcadedCoeff() {
    for (int i = 0; i < m_WeaponsCnt; ++i) {
        m_Weapons[i].SetArcadeCoefficient();
    }
}

void CMatrixRobotAI::SetWeaponToDefaultCoeff() {
    for (int i = 0; i < m_WeaponsCnt; ++i) {
        m_Weapons[i].SetDefaultCoefficient();
    }
}

bool CMatrixRobotAI::CheckFireDist(const D3DXVECTOR3 &point) {
    // CHelper::DestroyByGroup(0);
    for (int i = 0; i < m_WeaponsCnt; ++i) {
        if (m_Weapons[i].IsEffectPresent()) {
            D3DXVECTOR3 wpos(0, 0, 0);
            if (m_Weapons[i].GetWeaponPos(wpos)) {
                D3DXVECTOR3 hitpos(0, 0, 0);
                D3DXVECTOR3 out(0, 0, 0);
                auto tmp = point - wpos;
                D3DXVec3Normalize(&out, &tmp);
                out *= (m_Weapons[i].GetWeaponDist());
                // CHelper::Create(1,0)->Line(wpos, wpos+out);
                CMatrixMapStatic *hito = g_MatrixMap->Trace(&hitpos, wpos, wpos + out, TRACE_ALL, this);
                if (hito == g_MatrixMap->m_TraceStopObj) {
                    // if(POW2(m_Weapons[i].GetWeaponDist()) > D3DXVec3LengthSq(&(hitpos-wpos))){
                    return true;
                    //}
                }
            }
        }
    }
    return false;
}

// void SOrder::LogicTakt()
//{
////    CDText::T("orders", m_OrdersInPool);
//    switch(m_OrderType){
//        case ROT_MOVE_TO:
//            if(m_OrderPhase != ROBOT_MOVING)
//                m_OrderPhase = ROBOT_MOVING;
//            break;
//        case ROBOT_FIRE:
//            break;
//        case ROT_CAPTURE_FACTORY:
//            break;
//        default:
//            break;
//    }
//
//}
