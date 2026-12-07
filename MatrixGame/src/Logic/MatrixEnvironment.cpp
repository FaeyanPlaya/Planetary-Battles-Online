// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include "MatrixEnvironment.h"
#include "../BattleSnapshotAI.hpp"
#include "../Commands.hpp"
#include "MatrixRule.h"
#include "../MatrixMap.hpp"
#include "../MatrixRobot.hpp"
#include "../MatrixObjectCannon.hpp"
#include <algorithm>
#include <type_traits>
#include <utility>

CEnemy::CEnemy() {
    m_Enemy = NULL;
    m_EnemyKind = ENEMY_UNDEF;
    m_PrevEnemy = NULL;
    m_NextEnemy = NULL;
    m_DelSlowly = 0;
}

CEnemy::~CEnemy() {}

void CEnemy::ClassifyEnemy([[maybe_unused]] CMatrixMapStatic *relTo) {
    m_EnemyKind = ENEMY_ANY;
}

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
CInfo::CInfo() {
    m_EnemyCnt = 0;
    m_FirstEnemy = NULL;
    m_LastEnemy = NULL;
    m_EnemyKind = 0;
    m_Target = NULL;
    m_TargetAttack = NULL;
    m_PreviousAttackTarget = 0;
    m_TargetChange = 0;
    m_TargetChangeRepair = 0;
    m_TargetAngle = 0.0f;

    m_Place = -1;
    m_PlaceAdd = CPoint(-1, -1);
    m_PlaceNotFound = -1000000;
    m_OrderNoBreak = false;
    m_LastFire = 0;
    m_LastHitTarget = 0;
    m_LastHitEnemy = 0;
    m_LastHitFriendly = 0;

    m_BadPlaceCnt = 0;
    m_BadCoordCnt = 0;
    m_IgnoreCnt = 0;
}

CInfo::~CInfo() {
    Clear();
}

bool CInfo::UpdatePreviousAttackTarget() {
    const int current = m_TargetAttack ? m_TargetAttack->GetSimId() : 0;
    return std::exchange(m_PreviousAttackTarget, current) != current;
}

void CInfo::Clear(void) {
    DTRACE();
    CEnemy *enemies = m_FirstEnemy;

    while (enemies) {
        CEnemy *next = enemies->m_NextEnemy;
        HDelete(CEnemy, enemies, g_MatrixHeap);
        enemies = next;
    }
    m_FirstEnemy = NULL;
    m_LastEnemy = NULL;
    m_EnemyCnt = 0;
}

void CInfo::RemoveAllBuilding(CMatrixMapStatic *skip) {
    if (m_Target != skip && m_Target && m_Target->GetObjectType() == OBJECT_TYPE_BUILDING)
        m_Target = NULL;
    if (m_TargetAttack != skip && m_TargetAttack && m_TargetAttack->GetObjectType() == OBJECT_TYPE_BUILDING)
        m_TargetAttack = NULL;

    CEnemy *enemie = m_FirstEnemy;
    while (enemie) {
        CEnemy *e2 = enemie;
        enemie = enemie->m_NextEnemy;
        if (e2->GetEnemy() != skip && e2->GetEnemy()->GetObjectType() == OBJECT_TYPE_BUILDING) {
            LIST_DEL(e2, m_FirstEnemy, m_LastEnemy, m_PrevEnemy, m_NextEnemy);
            HDelete(CEnemy, e2, g_MatrixHeap);
            m_EnemyCnt--;
        }
    }
}

void CInfo::RemoveAllSlowely() {
    CEnemy *enemie = m_FirstEnemy;
    while (enemie) {
        CEnemy *e2 = enemie;
        enemie = enemie->m_NextEnemy;
        if (e2->m_DelSlowly) {
            if (e2->GetEnemy() == m_Target)
                m_Target = NULL;
            if (e2->GetEnemy() == m_TargetAttack)
                m_TargetAttack = NULL;

            LIST_DEL(e2, m_FirstEnemy, m_LastEnemy, m_PrevEnemy, m_NextEnemy);
            HDelete(CEnemy, e2, g_MatrixHeap);
            m_EnemyCnt--;
        }
    }
}

void CInfo::RemoveFromList(CMatrixMapStatic *ms) {
    if (m_Target == ms)
        m_Target = NULL;
    if (m_TargetAttack == ms)
        m_TargetAttack = NULL;

    CEnemy *enemy = SearchEnemy(ms);
    if (!enemy)
        return;

    RemoveFromList(enemy);
}

void CInfo::RemoveFromList(CEnemy *enemy) {
    LIST_DEL(enemy, m_FirstEnemy, m_LastEnemy, m_PrevEnemy, m_NextEnemy);
    HDelete(CEnemy, enemy, g_MatrixHeap);
    m_EnemyCnt--;
}

void CInfo::RemoveFromListSlowly(CMatrixMapStatic *ms) {
    CEnemy *enemy = SearchEnemy(ms);
    if (!enemy) {
        if (m_Target == ms)
            m_Target = NULL;
        if (m_TargetAttack == ms)
            m_TargetAttack = NULL;
        return;
    }

    enemy->m_DelSlowly++;
    if (enemy->m_DelSlowly >= 3) {
        if (m_Target == ms)
            m_Target = NULL;
        if (m_TargetAttack == ms)
            m_TargetAttack = NULL;

        LIST_DEL(enemy, m_FirstEnemy, m_LastEnemy, m_PrevEnemy, m_NextEnemy);
        HDelete(CEnemy, enemy, g_MatrixHeap);
        m_EnemyCnt--;
    }
}

void CInfo::AddToList(CMatrixMapStatic *ms) {
    DelIgnore(ms);

    CEnemy *enemy = HNew(g_MatrixHeap) CEnemy;
    enemy->SetEnemy(ms);
    enemy->ClassifyEnemy(ms);
    LIST_ADD(enemy, m_FirstEnemy, m_LastEnemy, m_PrevEnemy, m_NextEnemy);
    m_EnemyCnt++;
}

void CInfo::AddToListSlowly(CMatrixMapStatic *ms) {
    DelIgnore(ms);

    CEnemy *enemy = SearchEnemy(ms);
    if (enemy) {
        enemy->m_DelSlowly = 0;
        return;
    }

    enemy = HNew(g_MatrixHeap) CEnemy;
    enemy->SetEnemy(ms);
    enemy->ClassifyEnemy(ms);
    LIST_ADD(enemy, m_FirstEnemy, m_LastEnemy, m_PrevEnemy, m_NextEnemy);
    m_EnemyCnt++;
}

void CInfo::Reset() {
    m_EnemyKind = ENEMY_UNDEF;
    m_Target = NULL;
    m_TargetAttack = NULL;
}

CEnemy *CInfo::SearchEnemy(CMatrixMapStatic *ms) {
    CEnemy *enemie = m_FirstEnemy;
    while (enemie) {
        if (enemie->GetEnemy() == ms)
            return enemie;
        enemie = enemie->m_NextEnemy;
    }
    return NULL;
}

CMatrixMapStatic *CInfo::GetEnemyByKind(uint32_t kind) {
    CEnemy *enemies = m_FirstEnemy;
    while (enemies) {
        if (enemies->GetKind() == kind)
            return enemies->GetEnemy();
        enemies = enemies->m_NextEnemy;
    }
    return NULL;
}
void CInfo::AddBadPlace(int place) {
    if (IsBadPlace(place))
        return;

    if (m_BadPlaceCnt < 8) {
        m_BadPlace[m_BadPlaceCnt] = place;
        m_BadPlaceCnt++;
    }
    else {
        std::move(m_BadPlace + 1, m_BadPlace + 8, m_BadPlace);
        m_BadPlace[m_BadPlaceCnt - 1] = place;
    }
}

bool CInfo::IsBadPlace(int place) {
    for (int i = 0; i < m_BadPlaceCnt; i++) {
        if (m_BadPlace[i] == place)
            return true;
    }
    return false;
}

void CInfo::AddBadCoord(const CPoint &coord) {
    if (IsBadCoord(coord))
        return;

    if (m_BadCoordCnt < 16) {
        m_BadCoord[m_BadCoordCnt] = coord;
        m_BadCoordCnt++;
    }
    else {
        std::move(m_BadCoord + 1, m_BadCoord + 16, m_BadCoord);
        m_BadCoord[m_BadCoordCnt - 1] = coord;
    }
}

bool CInfo::IsBadCoord(const CPoint &coord) {
    for (int i = 0; i < m_BadCoordCnt; i++) {
        if (m_BadCoord[i] == coord)
            return true;
    }
    return false;
}

void CInfo::AddIgnore(CMatrixMapStatic *ms) {
    int empty = -1;
    for (int i = 0; i < m_IgnoreCnt; i++) {
        if (m_Ignore[i] == ms) {
            m_IgnoreTime[i] = g_MatrixMap->GetTime();
            return;
        }
        else if (empty < 0 && (m_Ignore[i] == NULL || (g_MatrixMap->GetTime() - m_IgnoreTime[i]) >= 5000)) {
            empty = i;
        }
    }

    if (empty >= 0) {
        m_Ignore[empty] = ms;
        m_IgnoreTime[empty] = g_MatrixMap->GetTime();
    }
    else if (m_IgnoreCnt < 16) {
        m_Ignore[m_IgnoreCnt] = ms;
        m_IgnoreTime[m_IgnoreCnt] = g_MatrixMap->GetTime();
        m_IgnoreCnt++;
    }
    else {
        std::move(m_Ignore + 1, m_Ignore + 16, m_Ignore);
        std::move(m_IgnoreTime + 1, m_IgnoreTime + 16, m_IgnoreTime);
        m_Ignore[m_IgnoreCnt - 1] = ms;
        m_IgnoreTime[m_IgnoreCnt - 1] = g_MatrixMap->GetTime();
    }
}

bool CInfo::IsIgnore(CMatrixMapStatic *ms) {
    for (int i = 0; i < m_IgnoreCnt; i++) {
        if (m_Ignore[i] == ms && (g_MatrixMap->GetTime() - m_IgnoreTime[i]) < 5000) {
            return true;
        }
    }
    return false;
}

void CInfo::DelIgnore(CMatrixMapStatic *ms) {
    for (int i = 0; i < m_IgnoreCnt; i++) {
        if (m_Ignore[i] == ms) {
            m_Ignore[i] = NULL;
        }
    }
}

namespace BattleSnapshot {
namespace {

int live_id(const CMatrixMapStatic *target) {
    if (!target) return 0;
    for (auto *o = CMatrixMapStatic::GetFirstLogic(); o; o = o->GetNextLogic())
        if (o == target) return o->GetSimId();
    return -1;
}

} // namespace

std::optional<RobotEnvironment> capture_robot_environment(const CInfo &e) {
    if (e.m_BadPlaceCnt < 0 || e.m_BadPlaceCnt > std::size(e.m_BadPlace) ||
        e.m_BadCoordCnt < 0 || e.m_BadCoordCnt > std::size(e.m_BadCoord) ||
        e.m_IgnoreCnt < 0 || e.m_IgnoreCnt > std::size(e.m_Ignore) || e.m_EnemyCnt < 0)
        return std::nullopt;
    RobotEnvironment state{e.m_EnemyKind, e.m_OrderNoBreak, live_id(e.m_Target), live_id(e.m_TargetAttack),
                           e.m_PreviousAttackTarget, e.m_TargetChange, e.m_TargetChangeRepair, e.m_TargetAngle,
                           e.m_Place, e.m_PlaceNotFound, e.m_PlaceAdd, e.m_LastFire, e.m_LastHitTarget,
                           e.m_LastHitEnemy, e.m_LastHitFriendly, {}, {}, {}, {}};
    state.bad_places.assign(e.m_BadPlace, e.m_BadPlace + e.m_BadPlaceCnt);
    state.bad_coordinates.assign(e.m_BadCoord, e.m_BadCoord + e.m_BadCoordCnt);
    for (int i = 0; i < e.m_IgnoreCnt; ++i)
        state.ignored.push_back({live_id(e.m_Ignore[i]), e.m_IgnoreTime[i]});
    for (auto *enemy = e.m_FirstEnemy; enemy; enemy = enemy->m_NextEnemy) {
        if (state.enemies.size() == static_cast<std::size_t>(e.m_EnemyCnt)) return std::nullopt;
        state.enemies.push_back({live_id(enemy->m_Enemy), enemy->m_DelSlowly, enemy->m_EnemyKind});
    }
    if (state.enemies.size() != static_cast<std::size_t>(e.m_EnemyCnt) || !valid_robot_environment(state))
        return std::nullopt;
    return state;
}

bool restore_robot_environment(CInfo &e, const RobotEnvironment &state) {
    if (!g_MatrixMap || !valid_robot_environment(state) || state.place >= g_MatrixMap->m_RN.m_PlaceCnt ||
        (state.extra_place.x >= 0 && !g_MatrixMap->MoveGetTest(state.extra_place.x, state.extra_place.y)) ||
        std::any_of(state.bad_places.begin(), state.bad_places.end(),
                    [](int place) { return place >= g_MatrixMap->m_RN.m_PlaceCnt; }))
        return false;
    const auto find = [](int id, CMatrixMapStatic *&target) {
        target = Commands::find(id);
        return id == 0 || target != nullptr;
    };
    CMatrixMapStatic *target, *attack_target;
    if (!find(state.target, target) || !find(state.attack_target, attack_target))
        return false;
    CMatrixMapStatic *ignored[std::extent_v<decltype(CInfo::m_Ignore)>]{};
    for (std::size_t i = 0; i < state.ignored.size(); ++i)
        if (!find(state.ignored[i].object, ignored[i])) return false;

    // Own the replacement list until every reference has been validated.
    CInfo staged;
    for (const auto &contact : state.enemies) {
        CMatrixMapStatic *enemy;
        if (!find(contact.object, enemy)) return false;
        auto *entry = HNew(g_MatrixHeap) CEnemy;
        entry->m_Enemy = enemy;
        entry->m_EnemyKind = contact.kind;
        entry->m_DelSlowly = contact.losing_ticks;
        LIST_ADD(entry, staged.m_FirstEnemy, staged.m_LastEnemy, m_PrevEnemy, m_NextEnemy);
        ++staged.m_EnemyCnt;
    }

    std::swap(e.m_FirstEnemy, staged.m_FirstEnemy);
    std::swap(e.m_LastEnemy, staged.m_LastEnemy);
    std::swap(e.m_EnemyCnt, staged.m_EnemyCnt);
    e.m_EnemyKind = state.enemy_kind;
    e.m_OrderNoBreak = state.order_no_break;
    e.m_Target = target;
    e.m_TargetAttack = attack_target;
    e.m_PreviousAttackTarget = state.last_target;
    e.m_TargetChange = state.target_change;
    e.m_TargetChangeRepair = state.repair_change;
    e.m_TargetAngle = state.target_angle;
    e.m_Place = state.place;
    e.m_PlaceNotFound = state.last_place_failure;
    e.m_PlaceAdd = state.extra_place;
    e.m_LastFire = state.last_fire;
    e.m_LastHitTarget = state.last_hit_target;
    e.m_LastHitEnemy = state.last_hit_enemy;
    e.m_LastHitFriendly = state.last_hit_friendly;
    e.m_BadPlaceCnt = static_cast<int>(state.bad_places.size());
    std::copy(state.bad_places.begin(), state.bad_places.end(), e.m_BadPlace);
    e.m_BadCoordCnt = static_cast<int>(state.bad_coordinates.size());
    std::copy(state.bad_coordinates.begin(), state.bad_coordinates.end(), e.m_BadCoord);
    e.m_IgnoreCnt = static_cast<int>(state.ignored.size());
    for (int i = 0; i < e.m_IgnoreCnt; ++i) {
        e.m_Ignore[i] = ignored[i];
        e.m_IgnoreTime[i] = state.ignored[i].time;
    }
    return true;
}

} // namespace BattleSnapshot
