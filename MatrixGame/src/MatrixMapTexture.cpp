// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include <new>

#include "MatrixMapTexture.hpp"
#include "MatrixMap.hpp"
#include "MatrixLoadProgress.hpp"
#include "MatrixTerSurface.hpp"

CBottomTextureUnion *CBottomTextureUnion::m_Textures;
int CBottomTextureUnion::m_TexturesCount;
CBottomTextureUnion *CBottomTextureUnion::s_Bound;

// static void FreeBottomTextureUnionHandler(DWORD, DWORD user)
//{
//    DTRACE();
//    CBottomTextureUnion * t= (CBottomTextureUnion *)user;
//    t->Unload();
//}

void CBottomTextureUnion::MakeFromBitmap(const CBitmap &bm) {
    m_Texture = CACHE_CREATE_TEXTUREMANAGED();
    // m_Texture->LoadFromBitmap(bm, D3DFMT_DXT1, 6);
    // The game's own atlas in 16 bits; a resource pack's larger one in 32.
    const bool larger = bm.SizeX() > TEX_BOTTOM_SIZE * g_MatrixMap->m_TexUnionDim;
    m_Texture->LoadFromBitmap(bm, !larger, 6);
}

void CBottomTextureUnion::MakeMapFromBitmap(int index, const CBitmap &bm) {
    if (index < 0 || index >= 4)
        return;
    if (m_Maps[index])
        CCache::Destroy(m_Maps[index]);
    m_Maps[index] = CACHE_CREATE_TEXTUREMANAGED();
    // 32 bits, whatever the size: a map's channels are numbers.
    m_Maps[index]->LoadFromBitmap(bm, false, 6);
}

bool CBottomTextureUnion::GetMaps(std::array<IDirect3DTexture9 *, 4> &out) {
    bool any = false;
    for (int i = 0; i < 4; ++i) {
        out[i] = m_Maps[i] ? m_Maps[i]->Tex() : NULL;
        any = any || out[i] != NULL;
    }
    return any;
}

CBottomTextureUnion *CBottomTextureUnion::BoundFor(IDirect3DBaseTexture9 *texture) {
    CBottomTextureUnion *u = s_Bound;
    if (u == NULL || texture == NULL || u->m_Texture == NULL || !u->HasMaps())
        return NULL;
    return u->m_Texture->Tex() == texture ? u : NULL;
}

CBottomTextureUnion::~CBottomTextureUnion(void) {
    DTRACE();
    for (CTextureManaged *&map : m_Maps) {
        if (map)
            CCache::Destroy(map);
        map = NULL;
    }
    if (m_Texture)
        CCache::Destroy(m_Texture);
}

void CBottomTextureUnion::Init(int n) {
    Clear();
    m_TexturesCount = n;
    m_Textures = (CBottomTextureUnion *)HAlloc(sizeof(CBottomTextureUnion) * n, g_MatrixHeap);
    for (int i = 0; i < n; ++i) {
        new(&m_Textures[i]) CBottomTextureUnion();
    }
}

void CBottomTextureUnion::Clear(void) {
    s_Bound = NULL;
    if (m_Textures) {
        for (int i = 0; i < m_TexturesCount; ++i) {
            m_Textures[i].~CBottomTextureUnion();
        }
        HFree(m_Textures, g_MatrixHeap);
        m_Textures = NULL;
    }
}
