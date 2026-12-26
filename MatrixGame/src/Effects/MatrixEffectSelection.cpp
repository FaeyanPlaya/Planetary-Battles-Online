// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include <new>
#if defined(__i386__) && defined(__GNUC__)
#include <xmmintrin.h>
#endif

#include "MatrixEffect.hpp"
#include "../MatrixMap.hpp"
#include <math.h>

#include "MatrixEffectSelection.hpp"

////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////

CMatrixEffectSelection::CMatrixEffectSelection(const D3DXVECTOR3 &pos, float r, DWORD color)
  : CMatrixEffect(), m_Pos(pos), m_Radius(r), m_InitRadius(r) {
    DTRACE();

    m_EffectType = EFFECT_SELECTION;

    m_Color_current = 0;

    m_SelCnt = Float2Int(M_PI_MUL(2 * r) / SEL_PP_DIST);
    if (m_SelCnt < 10)
        m_SelCnt = 10;
    m_Points = (SSelPoint *)HAlloc(sizeof(SSelPoint) * m_SelCnt, m_Heap);

    float da = M_PI_MUL(2.0 / float(m_SelCnt));

    for (int i = 0; i < m_SelCnt; ++i) {
        float s, c;
        D3DXVECTOR3 cpos;
        SinCos(float(i) * da, &s, &c);
        cpos.x = m_Pos.x + s * r;
        cpos.y = m_Pos.y + c * r;
        cpos.z = m_Pos.z;

        float sz = 1;
        for (int j = 0; j < SEL_BLUR_CNT; ++j) {
            if (m_BBTextures[BBT_SELDOT].IsIntense()) {
                new(&m_Points[i].m_Blur[j]) CBillboard(TRACE_PARAM_CALL cpos, SEL_SIZE * sz, 0, color,
                                                             m_BBTextures[BBT_SELDOT].tex);
            }
            else {
                new(&m_Points[i].m_Blur[j]) CBillboard(TRACE_PARAM_CALL cpos, SEL_SIZE * sz, 0, color,
                                                             &m_BBTextures[BBT_SELDOT].bbt);
            }
            // m_Points[i].m_Blur[j].SetIntense(true);
            sz *= 0.96f;

            SinCos(float(i) * da - (j * M_PI_MUL(2.0 / (float(m_SelCnt) * SEL_BLUR_CNT))), &s, &c);

            m_Points[i].m_Pos[j] = D3DXVECTOR3(s * r, c * r, 0);
        }
    }

    SetColor(color);
}
CMatrixEffectSelection::~CMatrixEffectSelection() {
    for (int i = 0; i < m_SelCnt; ++i) {
        m_Points[i].~SSelPoint();
    }
    HFree(m_Points, m_Heap);
}

void CMatrixEffectSelection::UpdatePositions(void) {
    for (int i = 0; i < m_SelCnt; ++i)
        for (int j = 0; j < SEL_BLUR_CNT; ++j)
            m_Points[i].m_Blur[j].SetPos(m_Pos + m_Points[i].m_Pos[j]);
}
void CMatrixEffectSelection::BeforeDraw(void) {}

void CMatrixEffectSelection::Draw(void) const
{
    DTRACE();

    for (int i = 0; i < m_SelCnt; ++i)
        for (int j = 0; j < SEL_BLUR_CNT; ++j)
            m_Points[i].m_Blur[j].Sort(g_MatrixMap->m_Camera.GetViewMatrix());
}

#if defined(__i386__) && defined(__GNUC__)
// Only batch neighbours. The next dot must see the previous dot's updated position.
__attribute__((target("sse2")))
static int accumulateNeighbours(const SSelPoint *points, int count, int i, D3DXVECTOR3 &dir) {
    const auto &p = points[i].m_Pos[0];
    int j = 0;
    for (; j + 4 <= count; j += 4) {
        const auto &a = points[j].m_Pos[0];
        const auto &b = points[j + 1].m_Pos[0];
        const auto &c = points[j + 2].m_Pos[0];
        const auto &d = points[j + 3].m_Pos[0];
        const auto x = _mm_sub_ps(_mm_set1_ps(p.x), _mm_setr_ps(a.x, b.x, c.x, d.x));
        const auto y = _mm_sub_ps(_mm_set1_ps(p.y), _mm_setr_ps(a.y, b.y, c.y, d.y));
        const auto z = _mm_sub_ps(_mm_set1_ps(p.z), _mm_setr_ps(a.z, b.z, c.z, d.z));
        const auto xy = _mm_add_ps(_mm_mul_ps(x, x), _mm_mul_ps(y, y));
        const auto length = _mm_sqrt_ps(_mm_add_ps(xy, _mm_mul_ps(z, z)));
        // Zero-length vectors (including self) contribute nothing.
        const auto zero = _mm_cmpeq_ps(length, _mm_setzero_ps());
        const auto one = _mm_set1_ps(1.0f);
        const auto inv = _mm_div_ps(_mm_andnot_ps(zero, one), _mm_or_ps(length, _mm_and_ps(zero, one)));
        float dx[4], dy[4], dz[4];
        _mm_storeu_ps(dx, _mm_mul_ps(x, inv));
        _mm_storeu_ps(dy, _mm_mul_ps(y, inv));
        _mm_storeu_ps(dz, _mm_mul_ps(z, inv));
        for (int k = 0; k < 4; ++k) {
            dir.x += dx[k];
            dir.y += dy[k];
            dir.z += dz[k];
        }
    }
    return j;
}
#endif

void CMatrixEffectSelection::Takt(float step) {
    DTRACE();

    float dtime = (0.1f * step);
    // if (dtime > 1) dtime = 1;

    if (m_ColorTime >= 0) {
        m_Color_current = LIC(m_ColorTo, m_ColorFrom, m_ColorTime * INVERT(SEL_COLOR_CHANGE_TIME));
        m_ColorTime -= step;
        if (m_ColorTime < 0) {
            m_Color_current = m_ColorTo;
        }
    }

    for (int i = 0; i < m_SelCnt; ++i) {
        D3DXVECTOR3 dir(0, 0, 0);
        int j = 0;
#if defined(__i386__) && defined(__GNUC__)
        static const bool sse2 = IsProcessorFeaturePresent(PF_XMMI64_INSTRUCTIONS_AVAILABLE);
        if (sse2) j = accumulateNeighbours(m_Points, m_SelCnt, i, dir);
#endif
        for (; j < m_SelCnt; ++j) {
            if (i == j)
                continue;
            D3DXVECTOR3 dir0;
            auto tmp = m_Points[i].m_Pos[0] - m_Points[j].m_Pos[0];
            D3DXVec3Normalize(&dir0, &tmp);
            dir += dir0;
        }

        D3DXVec3Normalize(&dir, &dir);

        D3DXVECTOR3 move;
        auto tmp = D3DXVECTOR3(0, 0, 1);
        D3DXVec3Cross(&move, &m_Points[i].m_Pos[0], &tmp);
        D3DXVec3Normalize(&move, &move);

        // if (i & 1)
        dir += move * SEL_SPEED;
        // else
        // dir -= move * SEL_SPEED;

        m_Points[i].m_Pos[0] += dir * dtime;

        D3DXVECTOR3 newpos(m_Points[i].m_Pos[0] + m_Pos);
        float z = g_MatrixMap->GetZ(newpos.x, newpos.y);

        m_Points[i].m_Pos[0].z = z + SEL_SIZE - m_Pos.z;
        if (m_Points[i].m_Pos[0].z < 0)
            m_Points[i].m_Pos[0].z = 0;

        float r = D3DXVec3Length(&m_Points[i].m_Pos[0]);
        if (r > m_Radius)
            m_Points[i].m_Pos[0] *= (m_Radius / r);
    }

    for (int i = 0; i < m_SelCnt; ++i) {
        for (int j = 1; j < SEL_BLUR_CNT; ++j) {
            D3DXVECTOR3 delta((m_Points[i].m_Pos[j - 1] - m_Points[i].m_Pos[j]));
            float x = D3DXVec3Length(&delta);
            if (x > 1) {
                m_Points[i].m_Pos[j] += delta * (x - 1) / x;
            }
        }
    }

    UpdatePositions();

    if (FLAG(m_Flags, SELF_KIP)) {
#ifdef _DEBUG
        g_MatrixMap->SubEffect(DEBUG_CALL_INFO, this);
#else
        g_MatrixMap->SubEffect(this);
#endif
        return;

        m_Radius -= dtime;
        if (m_Radius < 0) {
#ifdef _DEBUG
            g_MatrixMap->SubEffect(DEBUG_CALL_INFO, this);
#else
            g_MatrixMap->SubEffect(this);
#endif
            return;
        }

        for (int i = 0; i < m_SelCnt; ++i)
            for (int j = 0; j < SEL_BLUR_CNT; ++j) {
                DWORD c = (BYTE((m_Radius / m_InitRadius) * float(m_Color_current >> 24)) << 24) |
                          (m_Color_current & 0x00FFFFFF);

                m_Points[i].m_Blur[j].SetColor(c);
                // m_Points[i].m_Blur[j].SetAlpha( );
            }
    }
    else {
        for (int i = 0; i < m_SelCnt; ++i)
            for (int j = 0; j < SEL_BLUR_CNT; ++j) {
                m_Points[i].m_Blur[j].SetColor(m_Color_current);
            }
    }
}
void CMatrixEffectSelection::Release(void) {
    DTRACE();
    SetDIP();
    HDelete(CMatrixEffectSelection, this, m_Heap);
}
