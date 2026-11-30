// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#ifndef MATRIX_MAP_TEXTURE
#define MATRIX_MAP_TEXTURE

#include <array>

#include "Texture.hpp"

class CBottomTextureUnion : public CMain {
    CTextureManaged *m_Texture;
    // A resource pack's maps of the atlas, laid out as it is (_n, _s, _e, _e_s; made in BuildTexUnions). Null: none.
    CTextureManaged *m_Maps[4];

    static CBottomTextureUnion *m_Textures;
    static int m_TexturesCount;
    static CBottomTextureUnion *s_Bound;  // the atlas the land's drawing bound last (SetBound)

public:
    // DWORD   m_ID;

    CBottomTextureUnion(void) : m_Texture(NULL), m_Maps{} {}
    ~CBottomTextureUnion();

    static void StaticInit(void) {
        m_Textures = NULL;
        m_TexturesCount = 0;
        s_Bound = NULL;
    }

    void MakeFromBitmap(const CBitmap &bm);

    // The atlas of a resource pack's map (0 _n, 1 _s, 2 _e, 3 _e_s), 32 bits, as it is.
    void MakeMapFromBitmap(int index, const CBitmap &bm);
    bool HasMaps(void) const {
        for (const CTextureManaged *map : m_Maps)
            if (map)
                return true;
        return false;
    }
    // The textures of the maps (null where the atlas has none); false: it has none.
    bool GetMaps(std::array<IDirect3DTexture9 *, 4> &out);

    // The land's drawing says which atlas it binds, for the world pass (which reads the atlas's maps by it: the atlas
    // has no picture's name to find them by). BoundFor: the bound atlas, if it is this texture and has maps.
    static void SetBound(int i) { s_Bound = (i >= 0 && i < m_TexturesCount) ? &m_Textures[i] : NULL; }
    static CBottomTextureUnion *BoundFor(IDirect3DBaseTexture9 *texture);

    void Unload(void) {
        DTRACE();
        m_Texture->Unload();
        // m_ID = REMINDER_EMPTY;
    }

    void Prepare(void) { m_Texture->Preload(); }
    CTextureManaged *GetTexture(void) { return m_Texture; };

    static void Init(int n);
    static void Clear(void);
    static CBottomTextureUnion &Get(int i) { return m_Textures[i]; }
};

#endif