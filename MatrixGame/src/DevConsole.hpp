// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#ifndef DEV_CONSOLE_INCLUDE
#define DEV_CONSOLE_INCLUDE

typedef void (*CMD_HANDLER)(const std::wstring& cmd, const std::wstring& params);

struct SCmdItem
{
    const wchar *cmd;
    CMD_HANDLER handler;
};

class CMatrixHint;

#define DCON_ACTIVE SETBIT(0)
#define DCON_CURSOR SETBIT(1)
#define DCON_SHIFT  SETBIT(2)
#define DCON_FORMATION_TEMPLATES SETBIT(3)

#define DEV_CONSOLE_CURSOR_FLASH_PERIOD 300

class CDevConsole : public CMain {
    friend struct ConsoleInputFixture;
    DWORD m_Flags;

    static SCmdItem m_Commands[];

    std::wstring m_Text;
    int m_CurPos;

    int m_NextTime;
    int m_Time;
    CMatrixHint *m_FormationHint = nullptr;
    std::wstring m_FormationMarkup;

public:
    CDevConsole(void);
    ~CDevConsole();

    bool IsActive(void) const { return FLAG(m_Flags, DCON_ACTIVE); }
    void SetActive(bool active);
    void OpenFormationTemplates();
    void UpdateFormationTemplates();
    bool FormationClick(int x, int y);

    void ShowHelp(void);

    void Takt(int ms);
    void Keyboard(uint8_t vk, bool down);
};

#endif
