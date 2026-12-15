// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include "MatrixMap.hpp"
#include "DevConsole.hpp"
#include "GameLanguage.hpp"
#include "Interface/MatrixHint.hpp"
#include "MatrixSide.hpp"
#include "MatrixSoundManager.hpp"
#include "SettingsModel.hpp"
#include "UiTheme.hpp"

#include "CFile.hpp"

#include <utils.hpp>
#include <input.hpp>
#include <algorithm>

static void hHelp(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    g_MatrixMap->m_Console.ShowHelp();
}

static void hShadows(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    if (params.length() == 2) {
        g_Config.m_ShowStencilShadows = params[0] == '1';
        g_Config.m_ShowProjShadows = params[1] == '1';
    }
    g_MatrixMap->m_DI.T(L"Stencil shadows", g_Config.m_ShowStencilShadows ? L"ON" : L"OFF");
    g_MatrixMap->m_DI.T(L"Proj shadows", g_Config.m_ShowProjShadows ? L"ON" : L"OFF");
}

static void hCannon(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    if (params.length() == 1) {
        g_Config.m_CannonsLogic = params[0] == '1';
    }
    g_MatrixMap->m_DI.T(L"Cannon's logic", g_Config.m_CannonsLogic ? L"ON" : L"OFF");
}

static void hLog(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    if (params == L"s") {
        CSound::SaveSoundLog();
    }
    else if (params == L"e") {
        CBuf b;
        b.StrNZ("Effects:\n");

        for (int i = 0; i < EFFECT_TYPE_COUNT; ++i) {
            int cnt = 0;
            for (PCMatrixEffect e = g_MatrixMap->m_EffectsFirst; e != NULL; e = e->m_Next)
            {
                if (e->GetType() == (EEffectType)i) {
                    ++cnt;
                }
            }
            if (cnt == 0)
                continue;

            b.StrNZ(utils::format("%d - %d\n", i, cnt));
        }

        b.SaveInFile(L"log.txt");
    }
}

/**
 * @brief Generates a .dat file using loaded .txt config files at "cfg/robots/"
 *  TODO: fix segfault when attempting to buildcfg
 */
static void hBuildCFG(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    CBlockPar bpi;
    bpi.LoadFromTextFile(IF_PATH);

    CStorage stor(g_CacheHeap);

    CBlockPar data;
    data.CopyFrom(*g_MatrixData);
    data.BlockDelete(PAR_REPLACE);

    stor.StoreBlockPar(L"if", bpi);
    stor.StoreBlockPar(L"da", data);

    stor.Save(FILE_CONFIGURATION, true);
}

static void hTestSpdTrace(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    random::seed(1);
    D3DXVECTOR3 pos1, pos2;

    DWORD time1 = timeGetTime();

    for (int i = 0; i < 100000; ++i) {
        pos1.x = FRND(g_MatrixMap->m_Size.x * GLOBAL_SCALE);
        pos1.y = FRND(g_MatrixMap->m_Size.x * GLOBAL_SCALE);
        pos1.z = FRND(20) + 10;
        pos2.x = FRND(g_MatrixMap->m_Size.x * GLOBAL_SCALE);
        pos2.y = FRND(g_MatrixMap->m_Size.x * GLOBAL_SCALE);
        pos2.z = FRND(20) + 10;

        pos1.z += g_MatrixMap->GetZ(pos1.x, pos1.y);
        pos2.z += g_MatrixMap->GetZ(pos2.x, pos2.y);

        g_MatrixMap->Trace(NULL, pos1, pos2, TRACE_LANDSCAPE, NULL);
    }
    DWORD time2 = timeGetTime();

    g_MatrixMap->m_DI.T(L"Trace time (ms)", utils::format(L"%u", time2 - time1).c_str(), 5000);
}

static void hMusic(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    if (params == L"1")
        g_MatrixMap->RestoreMusicVolume();
    else if (params == L"0")
        g_MatrixMap->SetMusicVolume(0);
}

static void hCalcVis(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    g_MatrixMap->CalcVis();
}

static void hCompress(
    [[maybe_unused]] const std::wstring& cmd,
    [[maybe_unused]] const std::wstring& params)
{
    std::wstring name;
    if (CFile::FileExist(name, params.c_str())) {
        CBuf fil;
        CStorage out(g_CacheHeap);
        fil.LoadFromFile(params);

        CStorageRecord sr(L"0", g_CacheHeap);
        sr.AddItem(CStorageRecordItem(L"0", ST_BYTE));
        out.AddRecord(sr);

        CDataBuf *b = out.GetBuf(L"0", L"0", ST_BYTE);
        b->AddArray();
        b->AddToArray<BYTE>(0, (BYTE *)fil.Get(), fil.Len());

        CacheReplaceFileExt(name, params.c_str(), L".strg");

        out.Save(name.c_str(), true);
    }
}

SCmdItem CDevConsole::m_Commands[] = {
        {L"HELP", hHelp},   {L"SHADOWS", hShadows},       {L"CANNON", hCannon},
        {L"LOG", hLog},     {L"TRACESPD", hTestSpdTrace}, {L"BUILDCFG", hBuildCFG},
        {L"MUSIC", hMusic}, {L"COMPRESS", hCompress},     {L"CALCVIS", hCalcVis},

        {NULL, NULL}  // last
};

CDevConsole::CDevConsole(void) : m_Flags(0), m_Text{}, m_CurPos(0) {
    m_Time = 0;
    m_NextTime = 0;
}

CDevConsole::~CDevConsole() { SetActive(false); }

void CDevConsole::ShowHelp(void) {
    int i = 0;
    while (m_Commands[i].cmd != NULL) {
        std::wstring desc;

        if (i == 0)
            desc = L"Shows help";
        else if (i == 1)
            desc = L"Switch shadows : [0|1][0|1]";
        else if (i == 2)
            desc = L"Switch cannons logic : [0|1]";

        g_MatrixMap->m_DI.T(m_Commands[i].cmd, desc.c_str(), 5000);

        ++i;
    }
}

void CDevConsole::SetActive(bool active) {
    if (m_FormationHint) {
        m_FormationHint->Release();
        m_FormationHint = nullptr;
    }
    m_FormationMarkup.clear();
    RESETFLAG(m_Flags, DCON_FORMATION_TEMPLATES);
    INITFLAG(m_Flags, DCON_ACTIVE, active);
    if (active) {
        m_NextTime = g_MatrixMap->GetTime();
    }
}

void CDevConsole::OpenFormationTemplates() {
    SetActive(true);
    SETFLAG(m_Flags, DCON_FORMATION_TEMPLATES);
    m_Text.clear();
    m_CurPos = 0;
}

namespace {
constexpr Formations::Action choices[] = {Formations::Action::Line, Formations::Action::Column,
    Formations::Action::Wedge, Formations::Action::Free, Formations::Action::Hold, Formations::Action::Reset};
constexpr uint8_t choice_keys[] = {VK_F1, VK_F2, VK_F3, VK_F6, VK_F7, VK_F12};
constexpr int choice_width = 148, choice_height = 30;
}

bool CDevConsole::FormationClick(int x, int y) {
    if (!FLAG(m_Flags, DCON_FORMATION_TEMPLATES) || !m_FormationHint) return false;
    x -= m_FormationHint->m_PosX;
    y -= m_FormationHint->m_PosY;
    if (x < 0 || y < 0 || x >= m_FormationHint->m_Width || y >= m_FormationHint->m_Height) return false;
    x -= 12;
    y -= 24;
    if (x >= 0 && x < 3 * choice_width && y >= 0 && y < 2 * choice_height)
        Keyboard(choice_keys[3 * (y / choice_height) + x / choice_width], true);
    return true;
}

void CDevConsole::UpdateFormationTemplates() {
    if (!FLAG(m_Flags, DCON_FORMATION_TEMPLATES))
        return;

    const bool ru = GameLanguage::russian();
    auto *side = g_MatrixMap->GetPlayerSide();
    const bool has_squad = side && (side->m_CurrSel == GROUP_SELECTED || side->m_CurrSel == ROBOT_SELECTED) &&
                           Formations::Selection(*side).size() >= 2;
    const auto *help = has_squad
        ? (ru ? L"Строй запоминается автоматически. Esc — закрыть" : L"Formation remembered automatically. Esc to close")
        : (ru ? L"Выберите хотя бы двух роботов. Esc — закрыть" : L"Select at least two robots. Esc to close");
    constexpr int width = 446;
    constexpr auto font = L"Font.Heavy13";
    const auto colour = UiTheme::pick(0xff000000, UiTheme::Dark::text);
    auto markup = std::to_wstring(UiTheme::border()) +
                  L"|_BORDER:12:8:12:10|_FONT:Font.Heavy13|_WIDTH:446|_HEIGHT:146|_TEXTP:L|_TEXT: |_TEXTP:B";
    const wchar_t *labels[] = {ru ? L"F1   Линия" : L"F1   Line", ru ? L"F2   Колонна" : L"F2   Column",
        ru ? L"F3   Клин" : L"F3   Wedge", ru ? L"F6   Свободный марш" : L"F6   Free march",
        ru ? L"F7   Держать строй" : L"F7   Hold formation", ru ? L"F12   Сбросить" : L"F12   Reset"};
    for (int i = 0; i < 6; ++i)
        markup += SettingsModel::text_element(labels[i], font, colour, (i % 3) * choice_width,
                                              21 + (i / 3) * choice_height, choice_width, 1);
    markup += SettingsModel::text_element(ru ? L"Тяните ПКМ. Удерживайте Ctrl, чтобы закрепить угол"
                                             : L"Drag RMB to form ranks. Hold Ctrl to lock facing",
                                          font, colour, 0, 81, width, 1);
    markup += SettingsModel::text_element(help, font, colour, 0, 104, width, 1);
    if (markup != m_FormationMarkup) {
        CMatrixHint *hint = CMatrixHint::Build(markup, static_cast<CBlockPar *>(nullptr));
        if (m_FormationHint)
            m_FormationHint->Release();
        m_FormationHint = hint;
        m_FormationMarkup = std::move(markup);
    }
    m_FormationHint->Show((g_ScreenX - m_FormationHint->m_Width) / 2, 54);
}

void CDevConsole::Takt(int ms) {
    m_Time += ms;
    while (m_NextTime < m_Time) {
        m_NextTime += DEV_CONSOLE_CURSOR_FLASH_PERIOD;
        INVERTFLAG(m_Flags, DCON_CURSOR);
    }

    if (FLAG(m_Flags, DCON_FORMATION_TEMPLATES))
        return;

    std::wstring out{m_Text.c_str(), static_cast<size_t>(m_CurPos)};

    if (FLAG(m_Flags, DCON_CURSOR)) {
        out += L"|";
    }
    else {
    }
    if (m_CurPos < m_Text.length()) {
        out += std::wstring{m_Text.c_str() + m_CurPos};
    }
    else {
        out += L" ";
    }

    g_MatrixMap->m_DI.T(L"Console", out.c_str(), 1000);
}
void CDevConsole::Keyboard(uint8_t vk, bool down)
{
    if (down)
    {
        SETFLAG(m_Flags, DCON_CURSOR);
        if (FLAG(m_Flags, DCON_FORMATION_TEMPLATES)) {
            for (std::size_t i = 0; i < std::size(choices); ++i) {
                if (vk != choice_keys[i]) continue;
                if (Formations::Issue(*g_MatrixMap->GetPlayerSide(), choices[i])) SetActive(false);
                return;
            }
            if (vk == VK_ESCAPE) SetActive(false);
            return;
        }
        if (vk == VK_BACK)
        {
            if (m_CurPos > 0)
            {
                --m_CurPos;
                m_Text.erase(m_CurPos, 1);
            }
        }
        else if (vk == VK_DELETE)
        {
            if (m_CurPos < m_Text.length())
            {
                m_Text.erase(m_CurPos, 1);
            }
        }
        else if (vk == VK_LEFT)
        {
            if (m_CurPos > 0)
            {
                --m_CurPos;
            }
        }
        else if (vk == VK_RIGHT)
        {
            if (m_CurPos < m_Text.length())
            {
                ++m_CurPos;
            }
        }
        else if (vk == VK_HOME)
        {
            m_CurPos = 0;
        }
        else if (vk == VK_END)
        {
            m_CurPos = m_Text.length();
        }
        else if (vk == VK_RETURN)
        {
            std::wstring cmd;
            std::wstring params;
            int i = 0;
            while (i < m_Text.length())
            {
                if (m_Text[i] == ' ')
                    break;
                ++i;
            }
            cmd = std::wstring{m_Text.c_str(), static_cast<size_t>(i)};
            if (i < m_Text.length())
            {
                params = (m_Text.c_str() + i + 1);
            }

            for (auto& sym : cmd)
            {
                sym = towupper(sym);
            }

            i = 0;
            while (m_Commands[i].cmd != NULL)
            {
                if (m_Commands[i].cmd == cmd)
                {
                    m_Commands[i].handler(cmd, params);
                    m_Text.clear();
                    m_CurPos = 0;
                    break;
                }
                ++i;
            }
        }
        else if (vk == VK_ESCAPE)
        {
            if (m_Text.empty())
            {
                SetActive(false);
            }
            else
            {
                m_Text.clear();
                m_CurPos = 0;
            }
        }
        else if (vk == VK_SHIFT)
        {
            SETFLAG(m_Flags, DCON_SHIFT);
        }
        else
        {
            wchar c = static_cast<wchar>(VKey2Char(vk));
            if (c != 0)
            {
                if (!FLAG(m_Flags, DCON_SHIFT))
                {
                    if (c >= 'A' && c <= 'Z')
                    {
                        c |= 32;
                    }
                }
                m_Text.insert(m_CurPos, 1, c);
                ++m_CurPos;
            }
        }
    }
    else
    {
        if (vk == VK_SHIFT)
        {
            RESETFLAG(m_Flags, DCON_SHIFT);
        }
    }
}
