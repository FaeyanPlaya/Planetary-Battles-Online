// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include "MatrixWater.hpp"
#include "MatrixMap.hpp"
#include "MatrixObjectBuilding.hpp"
#include <math.h>

#include <random.hpp>

#include <algorithm>

namespace {
// The block's strips (as the tile's, BLOCK times as many vertices a side).
constexpr int block_side = WATER_SIZE * CMatrixWater::BLOCK;
constexpr int block_indices = (block_side * 2 + 2) * block_side + (block_side - 1) * 2;
}  // namespace

CTextureManaged *SInshorewave::m_Tex;
D3D_VB SInshorewave::m_VB;
int SInshorewave::m_VB_ref;

void SInshorewave::Create(int index, const D3DXVECTOR2 &pos, const D3DXVECTOR2 &dir, SInshorewave &iw) {
    DTRACE();
    D3DXVECTOR3 stop;
    float len = 10 + FRND(5);

    /*
    if (TRACE_STOP_NONE == g_MatrixMap->Trace(&stop, D3DXVECTOR3(pos.x, pos.y, WATER_LEVEL),
                                                    D3DXVECTOR3(pos.x, pos.y, WATER_LEVEL) + 100 * D3DXVECTOR3(dir.x,
    dir.y, 0), TRACE_LANDSCAPE))
    */
    { stop = D3DXVECTOR3(pos.x, pos.y, WATER_LEVEL) + D3DXVECTOR3(dir.x, dir.y, 0) * len; }

    float a = FSRND(0.2f);
    float sn = TableSin(a);
    float cs = TableCos(a);

    iw.pos = pos;
    iw.dir = D3DXVECTOR2(cs * dir.x - sn * dir.y, sn * dir.x + cs * dir.y);
    iw.len = len;
    iw.t = 0;
    iw.speed = FRND(0.3f) + 0.7f;
    iw.scale = 10;
    iw.m_Index = index;

    if (m_VB_ref == 0) {
        m_Tex = (CTextureManaged *)g_Cache->Get(CacheClass::TextureManaged, g_MatrixData->BlockGet(PAR_SOURCE_WATER)
                                                                           ->BlockGet(g_MatrixMap->m_WaterName)
                                                                           ->ParGet(PAR_SOURCE_WATER_INSHORE).c_str());
        g_Cache->Up(m_Tex);
    }
    ++m_VB_ref;
}

bool SInshorewave::PrepareVB(void) {
    DTRACE();
    if (IS_VB(m_VB))
        return true;

    SInshoreVertex *v;
    CREATE_VB(4 * sizeof(SInshoreVertex), INSHORE_FVF, m_VB);

    if (!IS_VB(m_VB))
        return false;

    LOCK_VB(m_VB, &v);

    v[0].p.x = -1;
    v[0].p.y = -1;
    v[0].p.z = 0;
    v[0].tu = 0;
    v[0].tv = 0;

    v[1].p.x = 1;
    v[1].p.y = -1;
    v[1].p.z = 0;
    v[1].tu = 1;
    v[1].tv = 0;

    v[3].p.x = 1;
    v[3].p.y = 1;
    v[3].p.z = 0;
    v[3].tu = 1;
    v[3].tv = 1;

    v[2].p.x = -1;
    v[2].p.y = 1;
    v[2].p.z = 0;
    v[2].tu = 0;
    v[2].tv = 1;

    UNLOCK_VB(m_VB);

    return true;
}

void SInshorewave::Release(void) {
    DTRACE();
    --m_VB_ref;
    if (m_VB_ref <= 0) {
        m_VB_ref = 0;
        if (IS_VB(m_VB)) {
            DESTROY_VB(m_VB);
        }
        m_Tex->Unload();
        m_Tex = NULL;
    }
}

void SInshorewave::DrawBegin(void) {
    DTRACE();

    if (!IS_VB(m_VB))
        return;

    ASSERT_DX(g_D3DD->SetFVF(INSHORE_FVF));

    // if (m_Intense) g_D3DD->SetRenderState(D3DRS_DESTBLEND,  D3DBLEND_ONE  );

    ASSERT_DX(g_D3DD->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));

    SetColorOpAnyOrder(0, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_TFACTOR);
    SetAlphaOpAnyOrder(0, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_TFACTOR);

    SetColorOpDisable(1);

    ASSERT_DX(g_D3DD->SetTexture(0, SInshorewave::m_Tex->Tex()));
    g_D3DD->SetStreamSource(0, GET_VB(SInshorewave::m_VB), 0, sizeof(SInshoreVertex));

    ASSERT_DX(g_D3DD->SetRenderState(D3DRS_ZWRITEENABLE, FALSE));

    // g_D3DD->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE );
}

void SInshorewave::DrawEnd(void) {
    DTRACE();

    ASSERT_DX(g_D3DD->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE));
    ASSERT_DX(g_D3DD->SetRenderState(D3DRS_ZWRITEENABLE, TRUE));

    // g_D3DD->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW );
}

void SInshorewave::Draw(void) {
    DTRACE();

    if (!IS_VB(m_VB))
        return;

    ///////
    float xx = pos.x + (dir.x) * t * len;
    float yy = pos.y + (dir.y) * t * len;

    // CHelper::Create(1,0)->Line( D3DXVECTOR3(xx,yy,-10), D3DXVECTOR3(xx,yy,10) );
    // return;

    D3DXMATRIX m;

    m._11 = dir.x * scale;
    m._12 = dir.y * scale;
    m._13 = 0;
    m._14 = 0;
    m._21 = -dir.y * scale;
    m._22 = dir.x * scale;
    m._23 = 0;
    m._24 = 0;
    m._31 = 0;
    m._32 = 0;
    m._33 = 1;
    m._34 = 0;
    m._41 = xx;
    m._42 = yy;
    m._43 = WATER_LEVEL;
    m._44 = 1;

    BYTE a = BYTE((KSCALE(t, 0, 0.6f) * 255) - (KSCALE(t, 0.6f, 1.0f) * 255));

    ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &m));

    g_D3DD->SetRenderState(D3DRS_TEXTUREFACTOR, (g_MatrixMap->m_InshorewaveColor & 0x00FFFFFF) | (a << 24));
    g_D3DD->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
}

////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////
CMatrixWater::CMatrixWater() : CMain() {
    DTRACE();

    //	m_WaterVB=NULL;
    m_WaterTex1 = NULL;
    m_WaterTex2 = NULL;

    m_VB = NULL;
    m_IB = NULL;
    m_BlockVB = NULL;
    m_BlockIB = NULL;

    const int pole = (WATER_SIZE) * (WATER_SIZE);
    for (int i = 0; i < pole; ++i) {
        // h[i] = (float)(rand()%255)/255.0f;
        // r[i] = (float)(rand()%1024)/2500.0f;//3024.0f;
        r[i] = WATER_WAVE_AMPLITUDE;  // was 512 / 2500, or rand()%1024 / 2500 (3024)
        f[i] = random::Rnd() % (SIN_TABLE_SIZE - 1);
    }

    m_angle = 0;
    m_next_time = WATER_TIME_PERIOD;
}

CMatrixWater::~CMatrixWater() {
    DTRACE();
    Clear();
}

void CMatrixWater::Clear() {
    DTRACE();
    InvalidateShoreMask();
    m_simple = m_maskFailed = false;
    if (IS_VB(m_VB)) {
        DESTROY_VB(m_VB);
    }
    if (IS_IB(m_IB)) {
        DESTROY_IB(m_IB);
    }
    if (IS_VB(m_BlockVB)) {
        DESTROY_VB(m_BlockVB);
    }
    if (IS_IB(m_BlockIB)) {
        DESTROY_IB(m_BlockIB);
    }
    m_WaterTex1 = NULL;
    m_WaterTex2 = NULL;
}

void CMatrixWater::Init() {
    DTRACE();

    CBlockPar *bp = g_MatrixData->BlockGet(PAR_SOURCE_WATER)->BlockGet(g_MatrixMap->m_WaterName);

    m_WaterTex1 = (CTextureManaged *)g_Cache->Get(CacheClass::TextureManaged, bp->ParGet(PAR_SOURCE_WATER_WATER).c_str());
    m_WaterTex2 = (CTextureManaged *)g_Cache->Get(CacheClass::TextureManaged, bp->ParGet(PAR_SOURCE_WATER_MIRROR).c_str());

    m_WaterTex1->Tex()->SetPriority(0xFFFFFFFF);
    m_WaterTex2->Tex()->SetPriority(0xFFFFFFFF);

    const int pole = (WATER_SIZE + 1) * (WATER_SIZE + 1);
    const int one_strip_idxs = (WATER_SIZE * 2 + 2);
    const int all_idxs = one_strip_idxs * WATER_SIZE + (WATER_SIZE - 1) * 2;
    const int pole_size = (WATER_SIZE) * (WATER_SIZE);

    CREATE_VB_DYNAMIC(pole * sizeof(SMatrixMapWaterVertex), MATRIX_WATER_VERTEX_FORMAT, m_VB);
    CREATE_IB16(all_idxs, m_IB);

    // build indexes

    WORD *ibuf;
    LOCK_IB(m_IB, &ibuf);
    int k = 0;

    for (int i = 0; i < WATER_SIZE; ++i) {
        if (k > 0) {
            ibuf[k + 0] = ibuf[k - 1];
            ibuf[k + 1] = (i + 1) * (WATER_SIZE + 1);

            k += 2;
        }

        ibuf[k++] = (i + 1) * (WATER_SIZE + 1);
        ibuf[k++] = i * (WATER_SIZE + 1);
        for (int j = 0; j < WATER_SIZE; ++j) {
            ibuf[k++] = (WORD)(j + (WATER_SIZE + 2)) + i * (WATER_SIZE + 1);
            ibuf[k++] = (WORD)(j + 1) + i * (WATER_SIZE + 1);
        }
    }
    UNLOCK_IB(m_IB);

    // The block: the same strips over BLOCK times as many vertices a side.
    {
        constexpr int n = WATER_SIZE * BLOCK;
        CREATE_VB_DYNAMIC((n + 1) * (n + 1) * sizeof(SMatrixMapWaterVertex), MATRIX_WATER_VERTEX_FORMAT, m_BlockVB);
        CREATE_IB16(block_indices, m_BlockIB);
        WORD *blocks;
        LOCK_IB(m_BlockIB, &blocks);
        int b = 0;
        for (int i = 0; i < n; ++i) {
            if (b > 0) {
                blocks[b] = blocks[b - 1];
                blocks[b + 1] = WORD((i + 1) * (n + 1));
                b += 2;
            }
            blocks[b++] = WORD((i + 1) * (n + 1));
            blocks[b++] = WORD(i * (n + 1));
            for (int j = 0; j < n; ++j) {
                blocks[b++] = WORD(j + (n + 2) + i * (n + 1));
                blocks[b++] = WORD(j + 1 + i * (n + 1));
            }
        }
        UNLOCK_IB(m_BlockIB);
    }

    FillVB(0);
}

// Combine the original depth fades at their native resolution. The one-texel
// rim clamps to opaque open sea, including beyond the edges of the map.
bool CMatrixWater::BuildShoreMask() {
    auto &map = *g_MatrixMap;
    constexpr int n = WATER_ALPHA_SIZE;
    const int width = map.m_GroupSize.x * n + 2, height = map.m_GroupSize.y * n + 2;
    if (width <= 2 || height <= 2 || width > int(g_D3DDCaps.MaxTextureWidth) ||
        height > int(g_D3DDCaps.MaxTextureHeight)) return false;
    IDirect3DTexture9 *atlas = nullptr;
    if (FAILED(g_D3DD->CreateTexture(width, height, 1, 0, D3DFMT_A8, D3DPOOL_MANAGED, &atlas, nullptr)))
        return false;
    D3DLOCKED_RECT dst;
    if (FAILED(atlas->LockRect(0, &dst, nullptr, 0))) {
        atlas->Release();
        return false;
    }
    auto *pixels = static_cast<byte *>(dst.pBits);
    for (int y = 0; y < height; ++y) std::fill_n(pixels + y * dst.Pitch, width, byte(255));
    bool ok = true;
    for (int y = 0; ok && y < map.m_GroupSize.y; ++y) {
        for (int x = 0; x < map.m_GroupSize.x; ++x) {
            auto *group = map.GetGroupByIndex(x, y);
            if (!group) continue; // Missing groups are open sea.
            if (!group->HasWater()) {
                // The normal renderer skips dry tiles entirely. Keep their openings
                // dry even after a base lift has been replaced by static ruins.
                for (int j = 0; j < n; ++j)
                    std::fill_n(pixels + (1 + y * n + j) * dst.Pitch + 1 + x * n, n, byte(0));
                continue;
            }
            auto *mask = group->GetWaterAlpha()->Tex();
            D3DSURFACE_DESC desc;
            D3DLOCKED_RECT src;
            if (!mask || FAILED(mask->GetLevelDesc(0, &desc)) || desc.Width != n || desc.Height != n ||
                FAILED(mask->LockRect(0, &src, nullptr, D3DLOCK_READONLY))) {
                ok = false;
                break;
            }
            // BuildWater stores alpha in the last byte of each supported format.
            const int stride = desc.Format == D3DFMT_A8 ? 1 : desc.Format == D3DFMT_A8R8G8B8 ? 4 : 2;
            for (int j = 0; j < n; ++j) {
                const auto *from = static_cast<const byte *>(src.pBits) + j * src.Pitch;
                auto *to = pixels + (1 + y * n + j) * dst.Pitch + 1 + x * n;
                for (int i = 0; i < n; ++i) to[i] = from[(i + 1) * stride - 1];
            }
            mask->UnlockRect(0);
            // Mixed coastal tiles can also contain a base shaft. Its map cells
            // have neither land nor water, independently of the building's lifetime.
            for (int cy = 0; cy < MAP_GROUP_SIZE; ++cy) {
                for (int cx = 0; cx < MAP_GROUP_SIZE; ++cx) {
                    const auto *cell = map.UnitGetTest(x * MAP_GROUP_SIZE + cx, y * MAP_GROUP_SIZE + cy);
                    if (!cell || cell->IsLand() || cell->IsWater() || cell->IsBridge()) continue;
                    const int left = cx * n / MAP_GROUP_SIZE;
                    const int right = ((cx + 1) * n + MAP_GROUP_SIZE - 1) / MAP_GROUP_SIZE;
                    const int bottom = ((cy + 1) * n + MAP_GROUP_SIZE - 1) / MAP_GROUP_SIZE;
                    for (int j = cy * n / MAP_GROUP_SIZE; j < bottom; ++j)
                        std::fill_n(pixels + (1 + y * n + j) * dst.Pitch + 1 + x * n + left, right - left, byte(0));
                }
            }
        }
    }
    // Also cover any overhang of the moving lift beyond the map opening.
    constexpr float step = float(MAP_GROUP_SIZE * GLOBAL_SCALE) / n;
    for (auto *obj = CMatrixMapStatic::GetFirstLogic(); ok && obj; obj = obj->GetNextLogic()) {
        if (!obj->IsBuilding() || !obj->IsBase()) continue;
        auto *base = obj->AsBuilding();
        const float top = base->m_BuildZ - 3.f + 2.7f; // GetFloorZ at full extension
        if (WATER_LEVEL >= top || WATER_LEVEL <= top + BASE_FLOOR_Z || !base->m_GGraph) continue;
        auto *lift = base->m_GGraph->GetByIdNE(1);
        if (!lift || !lift->m_Obj || !lift->m_Obj->VO()) continue;
        D3DXVECTOR3 lo, hi;
        lift->m_Obj->GetBound(lo, hi);
        // Base rotations are quarter turns. Include a half texel for linear filtering.
        const auto &m = base->GetMatrix();
        D3DXVECTOR3 a, b;
        D3DXVec3TransformCoord(&a, &lo, &m);
        D3DXVec3TransformCoord(&b, &hi, &m);
        const int x0 = std::max(1, 1 + int(floorf(std::min(a.x, b.x) / step)));
        const int x1 = std::min(width - 1, 1 + int(ceilf(std::max(a.x, b.x) / step)));
        const int y0 = std::max(1, 1 + int(floorf(std::min(a.y, b.y) / step)));
        const int y1 = std::min(height - 1, 1 + int(ceilf(std::max(a.y, b.y) / step)));
        if (x1 > x0)
            for (int j = y0; j < y1; ++j) std::fill_n(pixels + j * dst.Pitch + x0, x1 - x0, byte(0));
    }
    if (FAILED(atlas->UnlockRect(0)) || !ok) {
        atlas->Release();
        return false;
    }
    m_shore = atlas;
    return true;
}

void CMatrixWater::InvalidateShoreMask() {
    if (m_shore) m_shore->Release();
    m_shore = nullptr;
}

void CMatrixWater::SetSimple(bool enabled) {
    if (enabled && !m_shore && !m_maskFailed) m_maskFailed = !BuildShoreMask();
    const bool active = enabled && m_shore;
    if (m_simple && !active) FillVB(0);
    m_simple = active;
}

void CMatrixWater::DrawPlane(const D3DXMATRIX &m) {
    const auto &map = *g_MatrixMap;
    const auto &proj = map.m_Camera.GetProjMatrix();
    // Cover the far corners even on ultrawide displays. Keep UVs anchored
    // to the world grid, one original texture repeat per map group.
    const float radius = MAX_VIEW_DISTANCE * (1.f + fabsf(1.f / proj._11) + fabsf(1.f / proj._22));
    const float tile = float(MAP_GROUP_SIZE * GLOBAL_SCALE);
    const float extent = ceilf(radius / tile) + std::max(map.m_GroupSize.x, map.m_GroupSize.y);
    const float cx = 0.5f * map.m_GroupSize.x, cy = 0.5f * map.m_GroupSize.y;
    const auto corner = [&](float x, float y) {
        return SMatrixMapWaterVertex{{x * WATER_SIZE, y * WATER_SIZE, 0}, {0, 0, map.m_WaterNormalLen},
            (1.f + x * WATER_ALPHA_SIZE) / (2 + map.m_GroupSize.x * WATER_ALPHA_SIZE),
            (1.f + y * WATER_ALPHA_SIZE) / (2 + map.m_GroupSize.y * WATER_ALPHA_SIZE),
            float(x * WATER_SIZE * WATER_TEXTURE_SCALE), float(y * WATER_SIZE * WATER_TEXTURE_SCALE)};
    };
    const SMatrixMapWaterVertex plane[] = {corner(cx - extent, cy + extent), corner(cx - extent, cy - extent),
                                          corner(cx + extent, cy + extent), corner(cx + extent, cy - extent)};
    ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &m));
    if (g_WorldDrawHook) g_WorldDrawHook(true);
    ASSERT_DX(g_D3DD->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, plane, sizeof(plane[0])));
}

void CMatrixWater::BeforeDraw(void) {
    if (SInshorewave::m_Tex)
        SInshorewave::m_Tex->Preload();
    SInshorewave::PrepareVB();
    m_WaterTex1->Preload();
    m_WaterTex2->Preload();
}

void CMatrixWater::Draw(const D3DXMATRIX &m) {
    DTRACE();

    ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &m));

    // D3DXMATRIX tm;
    // D3DXMatrixTranspose(&tm, &m);
    // g_D3DD->SetVertexShaderConstantF(0, (float *)&tm, 4);

    // for (int i = 0; i<WATER_SIZE; ++i)
    //{
    //    ASSERT_DX(g_D3DD->DrawIndexedPrimitive(D3DPT_TRIANGLESTRIP,i*(WATER_SIZE+1),0,WATER_SIZE*2+2,0,WATER_SIZE*2));
    //}

    const int pole = (WATER_SIZE + 1) * (WATER_SIZE + 1);
    const int one_strip_idxs = (WATER_SIZE * 2 + 2);
    const int all_idxs = one_strip_idxs * WATER_SIZE + (WATER_SIZE - 1) * 2;

    if (g_WorldDrawHook)
        g_WorldDrawHook(true);  // (a shader pack's world pass)
    ASSERT_DX(g_D3DD->DrawIndexedPrimitive(D3DPT_TRIANGLESTRIP, 0, 0, pole, 0, all_idxs - 2));
}

void CMatrixWater::DrawBlock(const D3DXMATRIX &m) {
    constexpr int n = WATER_SIZE * BLOCK;
    ASSERT_DX(g_D3DD->SetTransform(D3DTS_WORLD, &m));
    if (g_WorldDrawHook)
        g_WorldDrawHook(true);  // (a shader pack's world pass)
    ASSERT_DX(g_D3DD->DrawIndexedPrimitive(D3DPT_TRIANGLESTRIP, 0, 0, (n + 1) * (n + 1), 0, block_indices - 2));
}

void CMatrixWater::BlockStreams() {
    // Expand only the latest wave sample, once across all passes that draw open sea.
    if (m_blockDirty && IS_VB(m_BlockVB)) {
        constexpr int n = WATER_SIZE * BLOCK;
        SMatrixMapWaterVertex *block;
        LOCK_VB_DYNAMIC(m_BlockVB, &block);
        for (int j = 0; j <= n; ++j) {
            for (int i = 0; i <= n; ++i) {
                SMatrixMapWaterVertex v = m_tile[(j % WATER_SIZE) * (WATER_SIZE + 1) + (i % WATER_SIZE)];
                v.v.x = float(i);
                v.v.y = float(j);
                v.tu = v.au = float(i) / float(WATER_SIZE);
                v.tv = v.av = float(j) / float(WATER_SIZE);
                block[j * (n + 1) + i] = v;
            }
        }
        UNLOCK_VB(m_BlockVB);
        m_blockDirty = false;
    }
    ASSERT_DX(g_D3DD->SetStreamSource(0, GET_VB(m_BlockVB), 0, sizeof(SMatrixMapWaterVertex)));
    ASSERT_DX(g_D3DD->SetIndices(GET_IB(m_BlockIB)));
}

void CMatrixWater::TileStreams() {
    ASSERT_DX(g_D3DD->SetStreamSource(0, GET_VB(m_VB), 0, sizeof(SMatrixMapWaterVertex)));
    ASSERT_DX(g_D3DD->SetIndices(GET_IB(m_IB)));
}

void CMatrixWater::Takt(int)
{
    bool skip = true;

    int k = 1;

    while (g_MatrixMap->GetTime() > m_next_time) {
        m_next_time += WATER_TIME_PERIOD;
        ++k;
        skip = false;
    }
    if (skip)
        return;

    if (m_simple) m_angle += k;
    else FillVB(k);
}

void CMatrixWater::FillVB(int k) {
    DTRACE();
    // building vertexes
    const int pole = (WATER_SIZE + 1) * (WATER_SIZE + 1);
    const int one_strip_idxs = (WATER_SIZE * 2 + 2);
    const int all_idxs = one_strip_idxs * WATER_SIZE + (WATER_SIZE - 1) * 2;
    const int pole_size = (WATER_SIZE) * (WATER_SIZE);

    m_angle += k;
    for (int zzz = 0; zzz < pole_size; ++zzz) {
        h[zzz] = r[zzz] * SinCosTable[(m_angle + f[zzz]) & (SIN_TABLE_SIZE - 1)];
    }

    int j;

    // Neighbour reads for normals belong in CPU memory, outside the write-only buffer.
    auto *vbuf = m_tile;
    // memcpy(pbuf,vbuf,pole*sizeof(SMatrixMapWaterVertex));

    float _1watersize = 1.0f / (WATER_SIZE);
    float u, v;
    float au, av;

    av = 0;
    v = 0;

    k = 0;
    int k1 = 0;
    for (j = 0; j < WATER_SIZE; ++j) {
        u = 0;
        au = 0;
        float hh = h[k1];
        for (int i = 0; i < WATER_SIZE; ++i, ++k) {
            vbuf[k].v.x = (float)i;
            vbuf[k].v.y = (float)j;
            vbuf[k].v.z = h[k1++];
            vbuf[k].tu = u;
            vbuf[k].tv = v;
            vbuf[k].au = au;
            vbuf[k].av = av;
            u += WATER_TEXTURE_SCALE;
            au += _1watersize;
        }
        vbuf[k].v.x = (float)WATER_SIZE;
        vbuf[k].v.y = (float)j;
        vbuf[k].v.z = hh;
        vbuf[k].tu = u;
        vbuf[k].tv = v;
        vbuf[k].au = au;
        vbuf[k].av = av;
        v += WATER_TEXTURE_SCALE;
        av += _1watersize;
        ++k;
    }
    u = 0;
    au = 0;
    for (int i = 0; i <= WATER_SIZE; ++i, ++k) {
        vbuf[k].v.x = (float)i;
        vbuf[k].v.y = (float)j;
        vbuf[k].v.z = vbuf[i].v.z;
        vbuf[k].tu = u;
        vbuf[k].tv = v;
        vbuf[k].au = au;
        vbuf[k].av = av;
        u += WATER_TEXTURE_SCALE;
        au += _1watersize;
    }

    // calculate normals
    for (int j = 0; j <= WATER_SIZE; ++j) {
        for (int i = 0; i <= WATER_SIZE; ++i) {
            int c = j * (WATER_SIZE + 1) + i;

            int il = (i) ? (i - 1) : (WATER_SIZE - 1);
            int ir = (i < WATER_SIZE) ? (i + 1) : (1);

            int ju = (j) ? (j - 1) : (WATER_SIZE - 1);
            int jd = (j < WATER_SIZE) ? (j + 1) : (1);

            int cl = j * (WATER_SIZE + 1) + il;
            int cr = j * (WATER_SIZE + 1) + ir;
            int cu = ju * (WATER_SIZE + 1) + i;
            int cd = jd * (WATER_SIZE + 1) + i;

            vbuf[c].n = D3DXVECTOR3(vbuf[cl].v.z - vbuf[cr].v.z, vbuf[cu].v.z - vbuf[cd].v.z, 1);
            D3DXVec3Normalize(&vbuf[c].n, &vbuf[c].n);

            vbuf[c].n *= g_MatrixMap->m_WaterNormalLen;

            // vbuf[c].n *= (GLOBAL_SCALE * (float)(MAP_GROUP_SIZE) / (float)(WATER_SIZE));
        }
    }

    SMatrixMapWaterVertex *dest;
    LOCK_VB_DYNAMIC(m_VB, &dest);
    std::copy_n(m_tile, pole, dest);
    m_blockDirty = true;
    UNLOCK_VB(m_VB);
}
