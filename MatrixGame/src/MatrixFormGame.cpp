// MatrixGame - SR2 Planetary battles engine
// Copyright (C) 2012, Elemental Games, Katauri Interactive, CHK-Games
// Licensed under GPLv2 or any later version
// Refer to the LICENSE file included

#include "MatrixFormGame.hpp"
#include "InterfaceHide.hpp"
#include "SimLab.hpp"
#include "ShaderRender.hpp"
#include "StandaloneRuntime.hpp"
#include "RenderStats.hpp"
#include <bit>
#include <chrono>
#include "ShaderPacks.hpp"
#include "Interface/CHistory.h"
#include "BattleNotice.hpp"
#include "BattleHistory.hpp"
#include "BattleStats.hpp"
#include "SettingsWindow.hpp"
#include "KeyBindings.hpp"
#include "NewBattle.hpp"
#include "NetBattle.hpp"
#include "Mods.hpp"
#include "ModApi.hpp"
#include "ModHooks.hpp"
#include "Shooter.hpp"
#include "BattleLoading.hpp"
#include "ScreenLayout.hpp"
#include "MatrixMap.hpp"
#include "MatrixRobot.hpp"
#include "MatrixFlyer.hpp"
#include "Effects/MatrixEffect.hpp"
#include "Effects/MatrixEffectSelection.hpp"
#include "Effects/MatrixEffectPointLight.hpp"
#include "Effects/MatrixEffectPath.hpp"
#include "Interface/CInterface.h"
#include "MatrixMultiSelection.hpp"
#include "MatrixMapStatic.hpp"
#include "Interface/CIFaceMenu.h"
#include "MatrixGameDll.hpp"
#include "MatrixInstantDraw.hpp"
#include "Interface/MatrixHint.hpp"
#include "MatrixObjectCannon.hpp"
#include "Interface/CCounter.h"
#include "MatrixGamePathUtils.hpp"
#include "DeviceRecovery.hpp"
#include "WindowDisplay.hpp"
#include "SoundBridge.hpp"

#include <input.hpp>

#include <time.h>
#include <sys/timeb.h>
#include "stdio.h"

#include <utils.hpp>
#include <stupid_logger.hpp>
#include <cheats.hpp>

#include <deque>
#include <string>
#include <chrono>
#include <format>

namespace {

using Input::isKeyPressed;
using Input::isVKeyPressed;

constexpr auto DOUBLEPRESS_TIME_DELTA = 200;

} // namespace

// The lab's shader test (SimLab ShaderShuffleMs): the shaders changed at random; the log says how.
void shuffle_shaders(std::uint32_t random)
{
    if (const std::string what = ShaderPacks::shuffle_choice(random); !what.empty()) lgr.info("SimLab: shaders {}")(what);
}

// Into the person's screenshots, said on the screen; or quietly into a file of its own (the lab's).
void make_screenshot(const std::wstring &to = {})
{
    static uint16_t index = 0;
    index++;

    std::wstring filename = to;
    if (filename.empty()) {
        const std::wstring screenshots_dir{PathToOutputFiles(FOLDER_NAME_SCREENSHOTS)};
        CreateDirectoryW(screenshots_dir.c_str(), NULL);
        filename = utils::format(
            L"%ls\\%ls-%ls-%03d.png",
            screenshots_dir.c_str(),
            FILE_NAME_SCREENSHOT,
            std::format(L"{:%Y-%m-%d-%H-%M-%S}", std::chrono::system_clock::now()).c_str(),
            index);
    }

    DeleteFileW(filename.c_str());

    if (Display::enabled() || !g_D3Dpp.Windowed) {
        IDirect3DSurface9 *pTargetSurface = NULL;
        HRESULT hr = D3D_OK;

        if (!g_D3Dpp.MultiSampleType)
            hr = g_D3DD->GetRenderTarget(0, &pTargetSurface);

        if (hr == D3D_OK) {
            D3DSURFACE_DESC desc;

            if (!g_D3Dpp.MultiSampleType) {
                hr = pTargetSurface->GetDesc(&desc);
            }
            else {
                desc.Width = g_ScreenX;
                desc.Height = g_ScreenY;
                desc.Format = D3DFMT_A8R8G8B8;
            }
            if (hr == D3D_OK) {
                IDirect3DSurface9 *pSurface = NULL;
                hr = g_D3DD->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM,
                                                         &pSurface, NULL);
                if (hr == D3D_OK) {
                    if (!g_D3Dpp.MultiSampleType) {
                        hr = g_D3DD->GetRenderTargetData(pTargetSurface, pSurface);
                    }
                    else {
                        hr = g_D3DD->GetFrontBufferData(0, pSurface);
                    }
                    if (hr == D3D_OK) {
                        D3DLOCKED_RECT lockrect;
                        hr = pSurface->LockRect(&lockrect, NULL, 0);
                        if (hr == D3D_OK) {
                            CBitmap bm;
                            bm.CreateRGB(desc.Width, desc.Height);

                            for (UINT y = 0; y < desc.Height; y++) {
                                unsigned char *buf_src = (unsigned char *)lockrect.pBits + lockrect.Pitch * y;
                                unsigned char *buf_des = (unsigned char *)bm.Data() + bm.Pitch() * y;

                                for (UINT x = 0; x < desc.Width; x++) {
                                    // memcpy(buf_des, buf_src, 3);
                                    buf_des[0] = buf_src[2];
                                    buf_des[1] = buf_src[1];
                                    buf_des[2] = buf_src[0];

                                    buf_src += 4;
                                    buf_des += 3;
                                }
                            }

                            pSurface->UnlockRect();

                            bm.SaveInPNG(filename.c_str());
                            if (to.empty())
                                g_MatrixMap->m_DI.T((L"Screen shot has been saved into " + filename).c_str(), L"");
                        }
                        else {
                            // LockRect fail
                            // OutputDebugStringA("LockRect fail\n");
                        }
                    }
                    else {
                        // GetRenderTargetData fail
                        // char s[256];
                        // sprintf_s(s, sizeof(s), "GetRenderTargetData fail - 0x%08X, %u, %d\n", hr, hr, hr);
                        // OutputDebugStringA(s);
                    }
                    pSurface->Release();
                }
                else {
                    // CreateOffscreenPlainSurface fail
                    // OutputDebugStringA("CreateOffscreenPlainSurface fail\n");
                }
            }
            else {
                // GetDesc fail
                // OutputDebugStringA("GetDesc fail\n");
            }

            if (pTargetSurface)
                pTargetSurface->Release();
        }
        else {
            // GetRenderTarget fail
            // OutputDebugStringA("GetRenderTarget fail\n");
        }

        return;
    }

    WinBitmap bm;
    CBitmap bmout;
    bmout.CreateRGB(g_ScreenX, g_ScreenY);

    HDC hdc = GetDC(g_Wnd);

    bm.SetHandle(CreateCompatibleBitmap(hdc, g_ScreenX, g_ScreenY));
    bm.SetDC(CreateCompatibleDC(hdc));
    if (SelectObject(bm.GetDC(), bm.GetHandle()) == 0) {
        ReleaseDC(g_Wnd, hdc);
        return;
    }
    BitBlt(bm.GetDC(), 0, 0, g_ScreenX, g_ScreenY, hdc, 0, 0, SRCCOPY);

    ReleaseDC(g_Wnd, hdc);

    bm.Save(true);

    bmout.Copy(CPoint(0, 0), bm.Size(), bm, CPoint(0, 0));
    bmout.SaveInPNG(filename.c_str());

    g_MatrixMap->m_DI.T((L"Screen shot has been saved: " + filename).c_str(), L"");
}

CFormMatrixGame::CFormMatrixGame() : CForm() {
    DTRACE();
    m_Name = L"MatrixGame";

    m_LastWorldX = 0;
    m_LastWorldY = 0;
    m_Action = 0;
}

CFormMatrixGame::~CFormMatrixGame() {
    DTRACE();
    Shooter::release();  // (a battle over in a robot: the Windows cursor free)
}

void CFormMatrixGame::Enter(void) {
    RenderStats::active = false;
    DTRACE();
    S3D_Default();
    D3DMATERIAL9 mtrl;
    ZeroMemory(&mtrl, sizeof(D3DMATERIAL9));
    mtrl.Diffuse.r = mtrl.Ambient.r = 1.0f;
    mtrl.Diffuse.g = mtrl.Ambient.g = 1.0f;
    mtrl.Diffuse.b = mtrl.Ambient.b = 1.0f;
    mtrl.Diffuse.a = mtrl.Ambient.a = 1.0f;
    mtrl.Specular.r = 0.5f;
    mtrl.Specular.g = 0.5f;
    mtrl.Specular.b = 0.5f;
    mtrl.Specular.a = 0.5f;
    g_D3DD->SetMaterial(&mtrl);
    g_D3DD->SetRenderState(D3DRS_SPECULARMATERIALSOURCE, D3DMCS_MATERIAL);

    D3DXVECTOR3 vecDir;
    D3DLIGHT9 light;
    ZeroMemory(&light, sizeof(D3DLIGHT9));
    light.Type = D3DLIGHT_DIRECTIONAL;  // D3DLIGHT_POINT;//D3DLIGHT_DIRECTIONAL;
    light.Diffuse.r = GetColorR(g_MatrixMap->m_LightMainColorObj);
    light.Diffuse.g = GetColorG(g_MatrixMap->m_LightMainColorObj);
    light.Diffuse.b = GetColorB(g_MatrixMap->m_LightMainColorObj);
    light.Ambient.r = 0.0f;
    light.Ambient.g = 0.0f;
    light.Ambient.b = 0.0f;
    light.Specular.r = GetColorR(g_MatrixMap->m_LightMainColorObj);
    light.Specular.g = GetColorG(g_MatrixMap->m_LightMainColorObj);
    light.Specular.b = GetColorB(g_MatrixMap->m_LightMainColorObj);
    // light.Range       = 0;
    light.Direction = g_MatrixMap->m_LightMain;
    //	light.Direction=D3DXVECTOR3(250.0f,-50.0f,-250.0f);
    //	D3DXVec3Normalize((D3DXVECTOR3 *)(&(light.Direction)),(D3DXVECTOR3 *)(&(light.Direction)));
    ASSERT_DX(g_D3DD->SetLight(0, &light));
    ASSERT_DX(g_D3DD->LightEnable(0, TRUE));

    g_MatrixMap->m_Cursor.SetVisible(true);
}

void CFormMatrixGame::Leave(void) {
    DTRACE();
    Shooter::release();
}

namespace {
// Pace presentation only. Keep the simulation clock and multiplayer ticks independent of the cap.
void pace_frame(int fps) {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point next;
    static int previous = 0;
    if (fps <= 0) {
        previous = 0;
        return;
    }
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(1)) / fps;
    auto now = Clock::now();
    if (fps != previous || now >= next) {
        previous = fps;
        next = now + period;
        return;
    }

    struct FrameTimer {
        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION is not defined by older Windows SDKs.
        HANDLE handle = nullptr;
        FrameTimer() {
            using CreateTimer = HANDLE(WINAPI *)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
            const auto create = std::bit_cast<CreateTimer>(
                GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateWaitableTimerExW"));
            if (create) handle = create(nullptr, nullptr, 0x2, TIMER_MODIFY_STATE | SYNCHRONIZE);
        }
        ~FrameTimer() { if (handle) CloseHandle(handle); }
    };
    static FrameTimer timer;
    while (now < next) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(next - now).count();
        LARGE_INTEGER due;
        due.QuadPart = -(ns + 99) / 100;
        if (!timer.handle || !SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE) ||
            WaitForSingleObject(timer.handle, INFINITE) != WAIT_OBJECT_0)
            Sleep(1);
        now = Clock::now();
    }
    // Compensate for small timer overshoots, but never catch up a missed frame.
    next = (now - next < period / 2 ? next : now) + period;
}
}

void CFormMatrixGame::Draw(void) {
    DTRACE();
    // Drawing and picking belong to this viewer; they never consume simulation draws.
    random::CosmeticScope cosmetic;

    if (!FLAG(g_MatrixMap->m_Flags, MMFLAG_VIDEO_RESOURCES_READY))
    {
        return;
    }

    CInstDraw::DrawFrameBegin();

    // A person back in a shared battle replays it undrawn (its objects wait for their pictures): only the
    // window that says how far, over the menu's colour.
    if (CMatrixMap::m_CatchingUp)
    {
        ASSERT_DX(g_D3DD->Clear(0, NULL, D3DCLEAR_ZBUFFER | D3DCLEAR_TARGET, 0xff14232c, 1.0f, 0));
        ASSERT_DX(g_D3DD->BeginScene());
        CMatrixHint::DrawAll();
        ASSERT_DX(g_D3DD->EndScene());
        Rendering::CheckPresentResult(g_D3DD->Present(NULL, NULL, NULL, NULL));
        return;
    }

    if (FLAG(g_MatrixMap->m_Flags, MMFLAG_AUTOMATIC_MODE))
    {
        g_MatrixMap->m_DI.T(L"Automatic mode", L"");
    }

    if (FLAG(g_Config.m_DIFlags, DI_DRAWFPS))
    {
        g_MatrixMap->m_DI.T(L"FPS", utils::format(L"%d", g_DrawFPS).c_str());
    }
    if (FLAG(g_Config.m_DIFlags, DI_TMEM))
    {
        g_MatrixMap->m_DI.T(L"Free Texture Mem", utils::format(L"%d", g_AvailableTexMem).c_str());
    }
    if (FLAG(g_Config.m_DIFlags, DI_TARGETCOORD))
    {
        g_MatrixMap->m_DI.T(
            L"Camera target",
            utils::format(
                L"%0.1f, %0.1f",
                g_MatrixMap->m_Camera.GetXYStrategy().x,
                g_MatrixMap->m_Camera.GetXYStrategy().y).c_str()
            );
    }
    if (FLAG(g_Config.m_DIFlags, DI_FRUSTUMCENTER))
    {
        g_MatrixMap->m_DI.T(
            L"Frustum Center",
            utils::format(
                L"%0.1f, %0.1f, %0.1f",
                g_MatrixMap->m_Camera.GetFrustumCenter().x,
                g_MatrixMap->m_Camera.GetFrustumCenter().y,
                g_MatrixMap->m_Camera.GetFrustumCenter().z).c_str()
            );
    }

    const bool stats = StandaloneSettings::current().render_stats;
    if (stats && !RenderStats::active) RenderStats::cpu = RenderStats::gpu = 0;
    if (stats && std::getenv("PBO_SHADER_TIMING")) {
        using Clock = std::chrono::steady_clock;
        static Clock::time_point last;
        static std::vector<double> samples;
        const auto now = Clock::now();
        static int warmup;
        if (!RenderStats::active) {
            samples.clear();
            warmup = 120; // exclude loading and the first shader compilations
        }
        if (warmup > 0) --warmup;
        else if (last != Clock::time_point{})
            samples.push_back(std::chrono::duration<double, std::milli>(now - last).count());
        last = now;
        if (samples.size() == 1000) {
            std::sort(samples.begin(), samples.end(), std::greater<>());
            auto fps = [&](int n) {
                double sum = 0;
                for (int i = 0; i < n; ++i) sum += samples[i];
                return 1000. * n / std::max(.001, sum);
            };
            lgr.notice("Frame pacing: {:.2f} fps, 1% low {:.2f}, 0.1% low {:.2f}, available texture memory {} MiB")(
                fps(1000), fps(10), fps(1), g_D3DD->GetAvailableTextureMem() >> 20);
            lgr.notice("Frame sample: CPU {:.2f} ms, GPU {:.2f} ms, simulation {:.2f} ms, {} model draws, {} triangles, {} trimmed")(
                RenderStats::cpu, RenderStats::gpu, RenderStats::simulation, RenderStats::frame.draws,
                RenderStats::frame.triangles, RenderStats::frame.trimmed);
            samples.clear();
        }
    }
    RenderStats::active = stats;
    const auto render_start = std::chrono::steady_clock::now();
    RenderStats::simulation = RenderStats::frame.simulation;
    RenderStats::frame = {};
    ShaderRender::timing_frame_begin();
    ShaderRender::time_begin(ShaderRender::Part::Preparation);
    g_MatrixMap->BeforeDraw();
    const auto prepared = std::chrono::steady_clock::now();
    ShaderRender::time_end(ShaderRender::Part::Preparation);
    ShaderRender::begin_frame();  // a shader pack's: the 3D into its texture (the clear below clears that)

    if (FLAG(g_Flags, GFLAG_STENCILAVAILABLE))
    {
#if defined _DEBUG
        // Magenta shows whatever the frame leaves undrawn.
        ASSERT_DX(g_D3DD->Clear(0, NULL, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL | D3DCLEAR_TARGET,
                                D3DCOLOR_XRGB(255, 0, 255), 1.0f, 0));
#elif defined BUILD_EXE
        // The sky and fog colour: past the far edge of the water (the top screen row on some maps
        // and views) the frame draws nothing, and the distance is fogged to this colour anyway.
        ASSERT_DX(g_D3DD->Clear(0, NULL, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL | D3DCLEAR_TARGET,
                                g_MatrixMap->m_SkyColor, 1.0f, 0));
#else
        ASSERT_DX(g_D3DD->Clear(0, NULL, D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0, 1.0f, 0));
#endif

        if (CInterface::ClearRects_GetCount() && !InterfaceHide::hidden())  // (the panels' places: no 3D under them)
            ASSERT_DX(g_D3DD->Clear(CInterface::ClearRects_GetCount(), CInterface::ClearRects_Get(),
                                    D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, D3DCOLOR_XRGB(255, 0, 255), 0.0f, 0));
    }
    else {
        ASSERT_DX(g_D3DD->Clear(0, NULL, D3DCLEAR_ZBUFFER, D3DCOLOR_XRGB(255, 0, 255), 1.0f, 0));

        if (CInterface::ClearRects_GetCount() && !InterfaceHide::hidden())  // (the panels' places: no 3D under them)
            ASSERT_DX(g_D3DD->Clear(CInterface::ClearRects_GetCount(), CInterface::ClearRects_Get(), D3DCLEAR_ZBUFFER,
                                    D3DCOLOR_XRGB(255, 0, 255), 0.0f, 0));
    }

    ASSERT_DX(g_D3DD->BeginScene());
#ifdef _DEBUG
    if (!FLAG(g_Flags, GFLAG_EXTRAFREERES)) {
        SETFLAG(g_Flags, GFLAG_RENDERINPROGRESS);
    }
#endif

    g_MatrixMap->Draw();
    ShaderRender::finish_scene();  // (Draw has done it, after the 3D; a frame never ends on the pack's texture)
    ShaderRender::finish_interface();  // (as that: Draw has done it before the cursor)

    if (m_Placing && !InterfaceHide::hidden()) DrawPlacement();
    ASSERT_DX(g_D3DD->EndScene());
    ShaderRender::timing_frame_end();
    const auto rendered = std::chrono::steady_clock::now();
    if (stats) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-render_start).count();
        RenderStats::cpu = RenderStats::cpu > 0 ? .9 * RenderStats::cpu + .1 * ms : ms;
    }
    if (m_ScreenshotPending) {
        m_ScreenshotPending = false;
        // Capture a complete frame before DISCARD presentation invalidates it.
        make_screenshot();
    }
    if (const auto shot = SimLab::shot_due(g_MatrixMap->GetTime())) make_screenshot(*shot);
    if (const auto random = SimLab::shader_shuffle_due(g_MatrixMap->GetTime())) shuffle_shaders(*random);
    const auto before_pace = std::chrono::steady_clock::now();
    pace_frame(StandaloneSettings::current().max_fps);
    const auto before_present = std::chrono::steady_clock::now();
    const HRESULT presented = g_D3DD->Present(NULL, NULL, NULL, NULL);
    Rendering::CheckPresentResult(presented);
    const auto end_draw = std::chrono::steady_clock::now();
    if (end_draw - render_start >= std::chrono::milliseconds(150)) {
        const auto ms = [](auto d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
        lgr.warning("Slow draw tick={} prepare_ms={} render_ms={} capture_ms={} pace_ms={} present_ms={}")(
            ms(end_draw.time_since_epoch()), ms(prepared - render_start), ms(rendered - prepared),
            ms(before_pace - rendered), ms(before_present - before_pace), ms(end_draw - before_present));
    }
#ifdef BUILD_EXE
    if (BattleLoading::presented(presented)) lgr.notice("Battle loading: first frame presented");
#endif

#ifdef _DEBUG
    RESETFLAG(g_Flags, GFLAG_RENDERINPROGRESS);
    RESETFLAG(g_Flags, GFLAG_EXTRAFREERES);
#endif

#ifdef MEM_SPY_ENABLE
    CDText::T("ALLOC", (int)SMemHeader::fullsize);

    std::string buff;
    CDText::Get(buff);

    SetWindowTextA(g_Wnd, buff.c_str());
#endif
}

void selcallback(CMatrixMapStatic *ms, uintptr_t param);

// What a frame selects: robots, buildings, and turrets (TurretControl).
static DWORD SelectionMask() {
    const auto turrets = ModHooks::hooks().turrets_selectable;  // the turret control mod's
    return TRACE_ROBOT | TRACE_BUILDING | (Mods::switches().turret_control && turrets && turrets() ? TRACE_CANNON : 0);
}

void CFormMatrixGame::Takt(int step) {
    DTRACE();

    // A device error replaces standalone audio, so sound handles from before it are dropped.
    if (SoundBridge::recover()) CSound::Clear();
    // Keep music queued even while display changes or a lost device skip the rest of the frame (it starts once the
    // battle runs smoothly).
    SoundBridge::battle_frame(timeGetTime());
    // The battle's notices expire in every kind of battle (the network loop also calls it).
    BattleNotice::update();

    if (Display::apply_pending(FLAG(g_MatrixMap->m_Flags, MMFLAG_VIDEO_RESOURCES_READY),
            [] { g_MatrixMap->ReleasePoolDefaultResources(); },
            [] { g_MatrixMap->CreatePoolDefaultResources(false); })) {
        ScreenLayout::update();
        return;
    }

    // A shared battle goes on while the device is lost (the lock screen, another program's exclusive
    // fullscreen): every other person would wait for this one. Only the drawing and interface stop.
    // (A person back in the battle replays it the same way, undrawn.)
    const bool lost = CMatrixMap::m_CatchingUp || g_MatrixMap->CheckLostDevice(!Commands::deferred());
    CMatrixMap::m_DeviceLost = lost && Commands::deferred();
    if (lost)
    {
        if (Commands::deferred()) g_MatrixMap->Takt(step);
        return;
    }
    // A size change can also complete through deferred device recovery.
    ScreenLayout::update();
    // (Tab may go up while the window is in the background.)
    if (!Input::isVKeyPressed(VK_TAB)) BattleStats::hold(false);
    BattleStats::update();
    BattleHistory::update();

    CMultiSelection::NewFrame();
    if (CMultiSelection::m_GameSelection) {
        SCallback cbs;
        cbs.mp = g_MatrixMap->m_Cursor.GetPos();
        cbs.calls = 0;
        CMultiSelection::m_GameSelection->UpdatePending(SelectionMask(), selcallback, (uintptr_t)&cbs);
    }

    Shooter::frame(step);  // (before the map's takt: its trace from the cursor in the middle)
    if (RenderStats::active) {
        const auto start = std::chrono::steady_clock::now();
        g_MatrixMap->Takt(step);
        RenderStats::frame.simulation += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
    } else g_MatrixMap->Takt(step);

    CPoint mp = g_MatrixMap->m_Cursor.GetPos();

    if (!g_MatrixMap->GetPlayerSide()->IsArcadeMode()) {
        if (mp.x >= 0 && mp.x < g_ScreenX && mp.y >= 0 && mp.y < g_ScreenY) {
            if (mp.x < MOUSE_BORDER)
                g_MatrixMap->m_Camera.MoveLeft();
            if (mp.x > (g_ScreenX - MOUSE_BORDER))
                g_MatrixMap->m_Camera.MoveRight();
            if (mp.y < MOUSE_BORDER)
                g_MatrixMap->m_Camera.MoveUp();
            if (mp.y > (g_ScreenY - MOUSE_BORDER))
                g_MatrixMap->m_Camera.MoveDown();
        }
    }

    if (g_MatrixMap->m_Console.IsActive())
        return;
    if (SettingsWindow::active())
        return;  // The arrow keys navigate the settings dialog instead of the camera.

    // (ConstructorKeys: the arrows are the constructor's while it is open.)
    if (!g_MatrixMap->GetPlayerSide()->IsArcadeMode() &&
        !(Mods::switches().constructor_keys && g_MatrixMap->GetPlayerSide()->m_ConstructPanel->IsActive()))
    {
        if (isKeyPressed(KA_SCROLL_LEFT) || isKeyPressed(KA_SCROLL_LEFT_ALT))
        {
            g_MatrixMap->m_Camera.MoveLeft();
        }
        if (isKeyPressed(KA_SCROLL_RIGHT) || isKeyPressed(KA_SCROLL_RIGHT_ALT))
        {
            g_MatrixMap->m_Camera.MoveRight();
        }
        if (isKeyPressed(KA_SCROLL_UP) || isKeyPressed(KA_SCROLL_UP_ALT))
        {
            g_MatrixMap->m_Camera.MoveUp();
        }
        if (isKeyPressed(KA_SCROLL_DOWN) || isKeyPressed(KA_SCROLL_DOWN_ALT))
        {
            g_MatrixMap->m_Camera.MoveDown();
        }
        if (isKeyPressed(KA_ROTATE_LEFT) || isKeyPressed(KA_ROTATE_LEFT_ALT))
        {
            g_MatrixMap->m_Camera.RotLeft();
        }
        if (isKeyPressed(KA_ROTATE_RIGHT) || isKeyPressed(KA_ROTATE_RIGHT_ALT))
        {
            g_MatrixMap->m_Camera.RotRight();
        }
    }

    {
        if (isKeyPressed(KA_ROTATE_UP))
        {
            g_MatrixMap->m_Camera.RotUp();
        }
        if (isKeyPressed(KA_ROTATE_DOWN))
        {
            g_MatrixMap->m_Camera.RotDown();
        }
    }
}

static int g_LastPosX;
static int g_LastPosY;

#if (defined _DEBUG) && !(defined _RELDEBUG)
static SEffectHandler point(DEBUG_CALL_INFO);
static CMatrixEffectPath *path = 0;
static CMatrixEffectSelection *sel = 0;
static CMatrixEffectRepair *repair = 0;

void selcallback(CMatrixMapStatic *ms, uintptr_t param) {
    if (ms->GetObjectType() == OBJECT_TYPE_MAPOBJECT)
        g_MatrixMap->m_DI.T(utils::format(L"%llu", (uintptr_t)ms).c_str(), L"Mesh", 1000);
    else if (ms->IsRobot())
        g_MatrixMap->m_DI.T(utils::format(L"%llu", (uintptr_t)ms).c_str(), L"Robot", 1000);
    else if (ms->IsCannon())
        g_MatrixMap->m_DI.T(utils::format(L"%llu", (uintptr_t)ms).c_str(), L"Cannon", 1000);
    else if (ms->IsBuilding())
        g_MatrixMap->m_DI.T(utils::format(L"%llu", (uintptr_t)ms).c_str(), L"Building", 1000);
    else if (ms->GetObjectType() == OBJECT_TYPE_FLYER)
        g_MatrixMap->m_DI.T(utils::format(L"%llu", (uintptr_t)ms).c_str(), L"Flyer", 1000);
    SideSelectionCallBack(ms, param);
}
#else

void selcallback(CMatrixMapStatic *ms, uintptr_t param) {
    SideSelectionCallBack(ms, param);
}

#endif

void CFormMatrixGame::MouseMove(int x, int y) {
    DTRACE();
    if (m_Placing) Dragged(x, y);

    CMatrixSideUnit *p_side = g_MatrixMap->GetPlayerSide();

    // Shooter (the shooter mod): in a robot or turret driven the mouse turns the view; the cursor stays in the middle.
    if (Shooter::mouse_move(x, y))
        return;

    if (g_MatrixMap->IsMouseCam()) {
        g_MatrixMap->m_Camera.RotateByMouse(x - g_MatrixMap->m_Cursor.GetPosX(), y - g_MatrixMap->m_Cursor.GetPosY());

        CPoint p = g_MatrixMap->m_Cursor.GetPos();
        ClientToScreen(g_Wnd, (LPPOINT)&p);

        // SetCursorPos(p.x, p.y);

        if (p_side->GetArcadedObject() && p_side->GetArcadedObject()->IsRobot()) {
            int dx = x - g_MatrixMap->m_Cursor.GetPosX();
            if (g_MatrixMap->m_Camera.RearView())
                dx = -dx;  // looking back the robot turns the other way for the same view
            if (Commands::deferred())
                p_side->MouseTurn(dx);  // a shared battle: as A or D, through the drive commands
            else if (dx < 0)
                p_side->GetArcadedObject()->AsRobot()->RotateRobotLeft();
            else if (dx > 0)
                p_side->GetArcadedObject()->AsRobot()->RotateRobotRight();
        }

        g_MatrixMap->m_Cursor.SetPos(x, y);

        return;
    }

    g_MatrixMap->m_Cursor.SetPos(x, y);
    if (!InterfaceHide::hidden()) {  // (hidden: the windows take no pointer)
        SettingsWindow::mouse_move(x, y);
        SettingsWindow::menu_mouse_move(x, y);
    }
    p_side->OnMouseMove();

    if (CMultiSelection::m_GameSelection) {
        CMultiSelection::m_GameSelection->Update(g_MatrixMap->m_Cursor.GetPos());
    }

    // interface
    SETFLAG(g_IFaceList->m_IfListFlags, MINIMAP_ENABLE_DRAG);

/*
    { // cell information

        float xx, yy;
        g_MatrixMap->CalcPickVector(CPoint(x,y), vDir);
        g_MatrixMap->UnitPickWorld(g_MatrixMap->GetFrustumCenter(),vDir,&xx,&yy);

        xx /= GLOBAL_SCALE;
        yy /= GLOBAL_SCALE;

        CDText::T("CELL", (CStr((int)xx) + "," + CStr((int)yy)).Get());
    }
*/
#if (defined _DEBUG) && !(defined _RELDEBUG)
    if (point.effect) {
        D3DXVECTOR3 pos = g_MatrixMap->m_TraceStopPos;
        pos.z += 10.0f;
        ((CMatrixEffectPointLight *)point.effect)->SetPos(pos);
    }
    if (sel) {
        D3DXVECTOR3 pos = g_MatrixMap->m_TraceStopPos;
        pos.z += 10.0f;
        sel->SetPos(pos);
    }
    if (repair) {
        D3DXVECTOR3 pos = g_MatrixMap->m_TraceStopPos;
        pos.z += 10.0f;
        repair->UpdateData(pos, D3DXVECTOR3(1, 0, 0));
    }
#endif
}

bool CFormMatrixGame::Dragged(int x, int y) {
    if (CPoint(x, y).Dist2(CPoint(m_StartX, m_StartY)) >= 64) m_Dragged = true;
    return m_Dragged;
}

void CFormMatrixGame::UpdateFront() {
    if (m_FacingLocked && (m_FrontX || m_FrontY)) return;
    const auto end = g_MatrixMap->m_TraceStopPos;
    const float dx = end.x - m_GroundX, dy = end.y - m_GroundY;
    const float length = std::hypot(dx, dy);
    if (length > .001f) {
        m_FrontX = dx / length;
        m_FrontY = dy / length;
    }
}

Commands::Command CFormMatrixGame::PlacementOrder() {
    UpdateFront();
    auto end = g_MatrixMap->m_TraceStopPos;
    if (m_FacingLocked) {
        // Keep the first corner fixed. Cursor distance still controls the number of files.
        const float length = std::max(1.f, std::hypot(end.x - m_GroundX, end.y - m_GroundY));
        end.x = m_GroundX + m_FrontX * length;
        end.y = m_GroundY + m_FrontY * length;
    }
    auto order = Formations::Drag(*g_MatrixMap->GetPlayerSide(), m_GroundX, m_GroundY, end.x, end.y, m_Append);
    const bool alt = Input::isVKeyPressed(VK_MENU) || Input::isVKeyPressed(VK_LMENU) || Input::isVKeyPressed(VK_RMENU);
    if (!m_ShiftAtPress && Input::isShiftPressed())
        order.params[0] = Formations::ByChassis;
    else if (alt)
        order.params[0] = Formations::ByRole;
    return order;
}

void CFormMatrixGame::DrawPlacement() {
    const auto mouse = g_MatrixMap->m_Cursor.GetPos();
    if (!Dragged(mouse.x, mouse.y) || g_IFaceList->m_InFocus != UNKNOWN ||
        g_MatrixMap->m_TraceStopObj == TRACE_STOP_NONE) return;
    auto &side = *g_MatrixMap->GetPlayerSide();
    const auto order = PlacementOrder();
    auto robots = Formations::Selection(side);
    if (robots.size() < 2) return;
    const auto places = side.FormationState().Preview(side, robots, order);
    struct Vertex { float x, y, z, rhw; DWORD colour; };
    std::vector<Vertex> lines;
    auto point = [&](float x, float y, DWORD colour) {
        const D3DXVECTOR3 pos(x, y, g_MatrixMap->GetZ(x, y) + 3);
        const auto p = g_MatrixMap->m_Camera.Project(pos, g_MatrixMap->GetIdentityMatrix());
        lines.push_back({p.x, p.y, 0, 1, colour});
    };
    const DWORD colour = places.empty() ? 0xffff4949 : 0xff92ff75;
    const float dx = m_FrontX, dy = m_FrontY;
    const auto mark = [&](float across, float forward) {
        point(order.x + dx * across + dy * forward, order.y + dy * across - dx * forward, colour);
    };
    constexpr float pitch = GLOBAL_SCALE_MOVE * (ROBOT_MOVECELLS_PER_SIZE + 1);
    const float half = pitch * order.params[2] * .5f;
    float depth = pitch * .5f * std::ceil(float(robots.size()) / order.params[2]);
    for (const auto &place : places) {
        const float x = (place.x + ROBOT_MOVECELLS_PER_SIZE / 2) * GLOBAL_SCALE_MOVE - order.x;
        const float y = (place.y + ROBOT_MOVECELLS_PER_SIZE / 2) * GLOBAL_SCALE_MOVE - order.y;
        depth = std::max(depth, std::abs(x * dy - y * dx) + pitch * .5f);
    }
    for (int sign : {-1, 1}) {
        mark(-half, sign * depth); mark(half, sign * depth);
        mark(sign * half, -depth); mark(sign * half, depth);
        mark(sign * 14.f, depth + 10); mark(0, depth + 32);
    }
    const auto repairs = std::ranges::count_if(robots, [](auto *r) { return r->HaveRepair(); });
    for (std::size_t i = 0; i < places.size(); ++i) {
        const float x = (places[i].x + ROBOT_MOVECELLS_PER_SIZE / 2) * GLOBAL_SCALE_MOVE;
        const float y = (places[i].y + ROBOT_MOVECELLS_PER_SIZE / 2) * GLOBAL_SCALE_MOVE;
        for (int segment = 0; segment < 24; ++segment)
            for (int j : {segment, segment + 1}) {
                const float angle = j * 6.2831853f / 24;
                point(x + 19 * std::cos(angle), y + 19 * std::sin(angle),
                      i + repairs >= places.size() ? 0xff45deff : colour);
            }
    }
    IDirect3DStateBlock9 *state = nullptr;
    if (FAILED(g_D3DD->CreateStateBlock(D3DSBT_ALL, &state))) return;
    g_D3DD->SetVertexShader(nullptr);
    g_D3DD->SetPixelShader(nullptr);
    g_D3DD->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    g_D3DD->SetRenderState(D3DRS_ZENABLE, FALSE);
    g_D3DD->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    g_D3DD->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    g_D3DD->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    g_D3DD->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    g_D3DD->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    g_D3DD->DrawPrimitiveUP(D3DPT_LINELIST, UINT(lines.size() / 2), lines.data(), sizeof(Vertex));
    state->Apply();
    state->Release();
}

void CFormMatrixGame::MouseKey(ButtonStatus status, int key, int x, int y) {
    DTRACE();

    // Win32 sends a double-click instead of the second down for two quick waypoints.
    if (status == B_DOUBLE && key == VK_RBUTTON && Mods::switches().order_queue && Input::isShiftPressed())
        status = B_DOWN;
    if (status == B_DOWN)
    {
        BattleHistory::key(uint8_t(key), true);  // Ctrl+click is not right Ctrl alone
        Input::onKeyDown(key);
    }
    else if (status == B_UP)
    {
        Input::onKeyUp(key);
    }

    if (m_Placing && status == B_UP && key == VK_RBUTTON) {
        m_Placing = false;
        auto *side = g_MatrixMap->GetPlayerSide();
        if (g_IFaceList->m_InFocus != UNKNOWN || g_MatrixMap->IsSpectating() || side->IsArcadeMode() ||
            FLAG(g_MatrixMap->m_Flags, MMFLAG_DIALOG_MODE) || IS_PREORDERING ||
            g_MatrixMap->m_TraceStopObj == TRACE_STOP_NONE || Formations::Selection(*side).empty()) return;
        if (!Dragged(x, y)) CommitGroundClick();
        else {
            auto order = PlacementOrder();
            if (!side->FormationState().Preview(*side, Formations::Selection(*side), order).empty())
                Commands::issue(std::move(order));
        }
        return;
    }
    if (status == B_DOWN) m_Placing = false;
    // The interface hidden: over a window the clicks go nowhere; the wheel and its button (turning) to the camera.
    if (InterfaceHide::hidden() && FLAG(g_MatrixMap->m_Flags, MMFLAG_DIALOG_MODE) && status != B_WHEEL &&
        key != VK_MBUTTON)
        return;
    if (!InterfaceHide::hidden() && (status == B_DOWN || status == B_DOUBLE) && key == VK_LBUTTON &&
        (NewBattle::menu_mouse_down(x, y) || SettingsWindow::mouse_down(x, y) || SettingsWindow::menu_mouse_down(x, y))) {
        return;
    }

    if (status == B_WHEEL) {
        if (!InterfaceHide::hidden() && SettingsWindow::mouse_wheel(key)) return;  // the keys page scrolls, the camera stays
        if (!InterfaceHide::hidden() && BattleHistory::wheel(key)) return;  // so does the battle's history
        while (key > 0) {
            g_MatrixMap->m_Camera.ZoomInStep();
            --key;
        }
        while (key < 0) {
            g_MatrixMap->m_Camera.ZoomOutStep();
            ++key;
        }

        return;
    }

    DCP();

    if (status == B_UP && key == VK_MBUTTON) {
        g_MatrixMap->MouseCam(false);
        return;
    }
    if (key == VK_MBUTTON && Shooter::captured())
        return;  // (Shooter: the mouse turns the view already)
    if (status == B_DOWN && key == VK_MBUTTON) {
        g_MatrixMap->MouseCam(true);
        // SetCursorPos(g_ScreenX/2, g_ScreenY/2);

        return;
    }

    DCP();

    m_Action = 0;

    /*
        if(Input::isVKeyPressed(VK_CONTROL) && down && key==VK_RBUTTON){
            D3DXVECTOR3 vpos,vdir;
            g_MatrixMap->CalcPickVector(CPoint(x,y), vdir);
            g_MatrixMap->UnitPickWorld(g_MatrixMap->GetFrustumCenter(),vdir,&m_LastWorldX,&m_LastWorldY);
            m_Action=1;
        }
    */
    DCP();

    if (status == B_UP && key == VK_LBUTTON) {
        DCP();
        CMatrixSideUnit *ps = g_MatrixMap->GetPlayerSide();
        if (CMultiSelection::m_GameSelection) {
            SCallback cbs;
            cbs.mp = CPoint(x, y);
            cbs.calls = 0;

            // A release can arrive before a frame has consumed the latest move.
            g_MatrixMap->m_Cursor.SetPos(x, y);
            CMultiSelection::m_GameSelection->Update(CPoint(x, y));
            CMultiSelection::m_GameSelection->UpdatePending(SelectionMask(), selcallback, (uintptr_t)&cbs);
            const std::vector<CMatrixCannon *> framed = CMultiSelection::m_GameSelection->Turrets();
            CMultiSelection::m_GameSelection->End();
            DCP();

            // TurretControl: a click on a built turret of the side selects it, a frame with turrets and no robots
            // selects them; with Shift they are added to the turrets selected (or taken out).
            CMatrixMapStatic *turret = g_MatrixMap->m_TraceStopObj;
            const auto clicked = ModHooks::hooks().turret_clicked;
            const bool turret_clicked = Mods::switches().turret_control && clicked && clicked(*ps, turret) &&
                                        !turret->DrivenByTeammate();
            if (turret_clicked || (!framed.empty() && !ps->GetCurSelGroup()->GetObjectsCnt())) {
                ps->SelectTurrets(turret_clicked ? std::vector<CMatrixCannon *>{turret->AsCannon()} : framed,
                                  isKeyPressed(KA_SHIFT));
                ps->GroupsUnselectSoft();
                ps->GetCurSelGroup()->RemoveAll();
                ps->SetCurGroup(NULL);
                ps->Reselect();
            }
            else if (1 /*cbs.calls > 0*/) {
                DCP();
                if (ps->GetCurSelGroup()->GetFlyersCnt() > 1 ||
                    ps->GetCurSelGroup()->GetRobotsCnt() > 1 ||
                    (ps->GetCurSelGroup()->GetFlyersCnt() + ps->GetCurSelGroup()->GetRobotsCnt()) > 1)
                {
                    ps->GetCurSelGroup()->RemoveBuildings();
                    if (isKeyPressed(KA_SHIFT) && ps->GetCurGroup())
                    {
                        CMatrixGroupObject *go = ps->GetCurSelGroup()->m_FirstObject;
                        while (go) {
                            if (ps->GetCurGroup()->FindObject(go->GetObject())) {
                                CMatrixGroupObject *go_tmp = go->m_NextObject;
                                ps->RemoveObjectFromSelectedGroup(go->GetObject());
                                go = go_tmp;
                                continue;
                            }
                            go = go->m_NextObject;
                        }
                        ps->AddToCurrentGroup();
                    }
                    else {
                        ps->SetCurGroup(ps->CreateGroupFromCurrent());
                    }
                    if (ps->GetCurGroup() && ps->GetCurGroup()->GetRobotsCnt() && ps->GetCurGroup()->GetFlyersCnt()) {
                        ps->GetCurGroup()->SortFlyers();
                    }
                    ps->Select(GROUP, NULL);
                }
                else if (ps->GetCurSelGroup()->GetFlyersCnt() == 1 && !ps->GetCurSelGroup()->GetRobotsCnt()) {
                    DCP();
                    ps->GetCurSelGroup()->RemoveBuildings();
                    if (isKeyPressed(KA_SHIFT) && ps->GetCurGroup()) {
                        if (ps->GetCurGroup()->FindObject(ps->GetCurSelGroup()->m_FirstObject->GetObject())) {
                            ps->RemoveObjectFromSelectedGroup(ps->GetCurSelGroup()->m_FirstObject->GetObject());
                        }
                        else {
                            ps->AddToCurrentGroup();
                        }
                        if (ps->GetCurGroup() && ps->GetCurGroup()->GetRobotsCnt() &&
                            ps->GetCurGroup()->GetFlyersCnt()) {
                            ps->GetCurGroup()->SortFlyers();
                        }
                        ps->Select(GROUP, NULL);
                    }
                    else {
                        ps->SetCurGroup(ps->CreateGroupFromCurrent());
                        ps->Select(FLYER, NULL);
                    }
                }
                else if (ps->GetCurSelGroup()->GetRobotsCnt() == 1 && !ps->GetCurSelGroup()->GetFlyersCnt()) {
                    DCP();
                    ps->GetCurSelGroup()->RemoveBuildings();
                    if (isKeyPressed(KA_SHIFT) && ps->GetCurGroup()) {
                        if (ps->GetCurGroup()->FindObject(ps->GetCurSelGroup()->m_FirstObject->GetObject())) {
                            ps->RemoveObjectFromSelectedGroup(ps->GetCurSelGroup()->m_FirstObject->GetObject());
                        }
                        else {
                            ps->AddToCurrentGroup();
                        }

                        if (ps->GetCurGroup() && ps->GetCurGroup()->GetRobotsCnt() &&
                            ps->GetCurGroup()->GetFlyersCnt()) {
                            ps->GetCurGroup()->SortFlyers();
                        }
                        ps->Select(GROUP, NULL);
                    }
                    else {
                        ps->SetCurGroup(ps->CreateGroupFromCurrent());
                        ps->Select(ROBOT, NULL);
                    }
                }
                else if (ps->GetCurSelGroup()->GetBuildingsCnt() && !ps->GetCurSelGroup()->GetRobotsCnt() &&
                         !ps->GetCurSelGroup()->GetFlyersCnt()) {
                    DCP();
                    ps->Select(BUILDING, ps->GetCurSelGroup()->m_FirstObject->GetObject());
                    ps->GroupsUnselectSoft();
                    ps->GetCurSelGroup()->RemoveAll();
                    ps->SetCurGroup(NULL);
                    ps->Reselect();
                }
            }
        }
        CMultiSelection::m_GameSelection = NULL;
    }
    DCP();

    if (g_IFaceList->m_InFocus == INTERFACE) {
        DCP();
        if (status == B_UP && key == VK_LBUTTON) {
            g_IFaceList->OnMouseLBUp();
        }
        else if ((status == B_DOWN || status == B_DOUBLE) && key == VK_LBUTTON) {
            g_IFaceList->OnMouseLBDown();
        }
        if (status == B_DOWN && key == VK_RBUTTON) {
            g_IFaceList->OnMouseRBDown();
        }
    }
    else if (g_IFaceList->m_InFocus == UNKNOWN && g_MatrixMap->IsSpectating()) {
        // Watching without control: no selection or orders on the battlefield.
        g_MatrixMap->m_Cursor.SetPos(x, y);
        return;
    }
    else if (g_IFaceList->m_InFocus == UNKNOWN) {  // or something else
        DCP();
        if ((status == B_DOWN || (status == B_DOUBLE && Mods::switches().formations)) && key == VK_RBUTTON) {
            DCP();
            auto *side = g_MatrixMap->GetPlayerSide();
            if (Mods::switches().formations && !IS_PREORDERING && !side->IsArcadeMode() &&
                side->m_CurrSel == GROUP_SELECTED && CanPlaceOnGround() &&
                side->GetCurGroup() && !side->GetCurGroup()->GetFlyersCnt() && Formations::Selection(*side).size() >= 2) {
                if (status == B_DOUBLE) Input::onKeyDown(key);
                m_FacingLocked = m_Dragged = false;
                m_FrontX = m_FrontY = 0;
                m_Landscape = g_MatrixMap->m_TraceStopObj == TRACE_STOP_LANDSCAPE;
                m_StartX = x;
                m_StartY = y;
                m_GroundX = g_MatrixMap->m_TraceStopPos.x;
                m_GroundY = g_MatrixMap->m_TraceStopPos.y;
                m_ShiftAtPress = Input::isShiftPressed();
                m_Append = Mods::switches().order_queue && m_ShiftAtPress;
                m_Placing = true;
                return;
            }
            if (status == B_DOUBLE) side->OnRButtonDouble(CPoint(x, y));
            else side->OnRButtonDown(CPoint(x, y));
        }
        else if (status == B_DOWN && key == VK_LBUTTON) {
            DCP();
            if (CMultiSelection::m_GameSelection == NULL &&
                !g_MatrixMap->GetPlayerSide()->IsArcadeMode() &&
                !IS_PREORDERING_NOSELECT &&
                g_MatrixMap->GetPlayerSide()->m_CurrentAction != BUILDING_TURRET)
            {
                int dx = 0, dy = 0;
                if (IS_TRACE_STOP_OBJECT(g_MatrixMap->m_TraceStopObj) && IS_TRACE_UNIT(g_MatrixMap->m_TraceStopObj)) {
                    dx = 2;
                    dy = 2;
                }
                CMultiSelection::m_GameSelection = CMultiSelection::Begin(
                        CPoint(g_MatrixMap->m_Cursor.GetPos().x - dx, g_MatrixMap->m_Cursor.GetPos().y - dy));
                if (CMultiSelection::m_GameSelection) {
                    SCallback cbs;
                    cbs.mp = g_MatrixMap->m_Cursor.GetPos();
                    cbs.calls = 0;

                    CMultiSelection::m_GameSelection->Update(g_MatrixMap->m_Cursor.GetPos(),
                                                             TRACE_ROBOT | TRACE_BUILDING, selcallback, (uintptr_t)&cbs);
                }
            }
            g_MatrixMap->GetPlayerSide()->OnLButtonDown(CPoint(x, y));
        }
        else if (status == B_UP && key == VK_RBUTTON) {
            DCP();
            g_MatrixMap->GetPlayerSide()->OnRButtonUp(CPoint(x, y));
        }
        else if (status == B_UP && key == VK_LBUTTON) {
            DCP();
            CMatrixSideUnit *ps = g_MatrixMap->GetPlayerSide();
            ps->OnLButtonUp(CPoint(x, y));
        }
        else if (status == B_DOUBLE && key == VK_LBUTTON) {
            DCP();
            g_MatrixMap->GetPlayerSide()->OnLButtonDouble(CPoint(x, y));
        }
        else if (status == B_DOUBLE && key == VK_RBUTTON) {
            DCP();
            g_MatrixMap->GetPlayerSide()->OnRButtonDouble(CPoint(x, y));
        }
    }
}

void ExitRequestHandler(void);
void ConfirmCancelHandler(void);
void ResetRequestHandler(void);
void SurrenderRequestHandler(void);

void CFormMatrixGame::Keyboard(bool down, uint8_t vk)
{
    DTRACE();

    if (down && m_Placing && vk == VK_ESCAPE) {
        m_Placing = false;
        return;
    }
    // The battle's history: right Ctrl alone opens and closes it; while open it takes its scroll keys and Esc.
    if (m_Placing && (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL)) {
        if (down && !m_FacingLocked && !m_FrontX && !m_FrontY && g_MatrixMap->m_TraceStopObj != TRACE_STOP_NONE)
            UpdateFront();
        m_FacingLocked = down;
    }
    else if (BattleHistory::key(vk, down)) return;

    if (down)
    {
        Input::onKeyDown(vk);
        g_MatrixMap->m_VKeyDown = vk;
    }
    else
    {
        Input::onKeyUp(vk);
        g_MatrixMap->m_VKeyDown = 0;
    }

    if (g_MatrixMap->m_Console.IsActive())
    {
        g_MatrixMap->m_Console.Keyboard(vk, down);
        return;
    }

    // The battle's statistics while Tab is held.
    if (vk == VK_TAB)
    {
        BattleStats::hold(down);
        return;
    }

    if (vk == VK_F9 && down)
    {
        if (Display::enabled()) m_ScreenshotPending = true;
        else make_screenshot();
        return;
    }

    // The interface fixes' HideInterface: its key hides the interface and shows it; over a window hidden, no other key.
    if (InterfaceHide::key(vk, down)) return;
    if (InterfaceHide::hidden() && FLAG(g_MatrixMap->m_Flags, MMFLAG_DIALOG_MODE)) return;

    if (NewBattle::menu_keyboard(vk, down) || SettingsWindow::keyboard(vk, down))
    {
        return;
    }

#ifdef CHEATS_ON
    if (down && Cheats::processInput(vk))
    {
        return;
    }
#endif

    if (vk == VK_RETURN && down)
    {
        if (g_MatrixMap->m_DialogModeName && (g_MatrixMap->m_DialogModeHints.size() > 1 ||
                                              wcscmp(g_MatrixMap->m_DialogModeName, TEMPLATE_DIALOG_MENU) != 0)) {
            g_IFaceList->PressHintButton(HINT_OK);
            return;
        }
    }

    if (vk == VK_C && down) {
        if (g_MatrixMap->m_DialogModeName && wcscmp(g_MatrixMap->m_DialogModeName, TEMPLATE_DIALOG_MENU) == 0 &&
            g_MatrixMap->m_DialogModeHints.size() == 1 && SettingsWindow::available()) {
            SettingsWindow::open();
            return;
        }
    }
    if (vk == VK_E && down) {
        if (g_MatrixMap->m_DialogModeName && wcscmp(g_MatrixMap->m_DialogModeName, TEMPLATE_DIALOG_MENU) == 0) {
            if (g_MatrixMap->m_DialogModeHints.size() > 1) {}
            else {
                ExitRequestHandler();
                return;
            }
        }
    }
    if (vk == VK_S && down && !g_MatrixMap->IsSpectating()) {  // a spectator gave up already
        if (g_MatrixMap->m_DialogModeName && wcscmp(g_MatrixMap->m_DialogModeName, TEMPLATE_DIALOG_MENU) == 0) {
            if (g_MatrixMap->m_DialogModeHints.size() > 1) {}
            else {
                SurrenderRequestHandler();
                return;
            }
        }
    }
    if (vk == VK_R && down && !Commands::deferred()) {  // no restart with several people
        if (g_MatrixMap->m_DialogModeName && wcscmp(g_MatrixMap->m_DialogModeName, TEMPLATE_DIALOG_MENU) == 0) {
            if (g_MatrixMap->m_DialogModeHints.size() > 1) {}
            else {
                ResetRequestHandler();
                return;
            }
        }
    }

    if (vk == VK_ESCAPE && down) {
        if (FLAG(g_MatrixMap->m_Flags, MMFLAG_FULLAUTO)) {
            g_ExitState = 1;
            SETFLAG(g_Flags, GFLAG_EXITLOOP);

            return;
        }

        if (g_MatrixMap->m_DialogModeName && wcscmp(g_MatrixMap->m_DialogModeName, TEMPLATE_DIALOG_MENU) == 0) {
            if (g_MatrixMap->m_DialogModeHints.size() > 1) {
                ConfirmCancelHandler();
            }
            else {
                g_MatrixMap->LeaveDialogMode();
            }
            return;
        }

        if (FLAG(g_MatrixMap->m_Flags, MMFLAG_DIALOG_MODE)) {
            // DialogEsc: the dialogs before and after the battle close as Enter does (the original ignored Esc).
            if (const auto esc = ModHooks::hooks().dialog_esc; Mods::switches().dialog_esc && esc)
                esc();
            return;
        }

        if (g_MatrixMap->GetPlayerSide()->GetArcadedObject()) {
            g_IFaceList->LiveRobot();
            return;
        }

#ifdef _TRACE
        // TODO: check this SHIFTs, not sure if this part works
        if (Input::isVKeyPressed(VK_LSHIFT))
        {
            g_ExitState = 2;
            // SETFLAG(g_Flags, GFLAG_EXITLOOP);
            g_MatrixMap->EnterDialogMode(TEMPLATE_DIALOG_LOOSE);
            return;
        }
        if (Input::isVKeyPressed(VK_RSHIFT))
        {
            g_ExitState = 3;
            // SETFLAG(g_Flags, GFLAG_EXITLOOP);
            g_MatrixMap->EnterDialogMode(TEMPLATE_DIALOG_WIN);
            return;
        }
#endif
        g_MatrixMap->EnterDialogMode(TEMPLATE_DIALOG_MENU);
        return;
    }

    if (down)
    {
        if (isKeyPressed(KA_CAM_SETDEFAULT))
        {
            g_MatrixMap->m_Camera.ResetAngles();
            return;
        }

        CMatrixSideUnit *ps = g_MatrixMap->GetPlayerSide();
        if (vk == VK_PAUSE) {
            g_MatrixMap->Pause(!g_MatrixMap->IsPaused());
            return;
        }
        if (g_MatrixMap->IsSpectating())
            return;  // watching without control: no unit or building keys

        if (ps->IsRobotMode()) {
            CMatrixRobotAI *robot = ps->GetArcadedObject()->AsRobot();

            // ManualExtras (the manual control+ mod): its keys (the bomb on F, E going sideways).
            const auto extra = ModHooks::hooks().drive_key;
            const bool extras = Mods::switches().manual_extras && extra;
            if (extras && extra(*ps, *robot, vk))
                return;
            if (!extras && isKeyPressed(KA_UNIT_BOOM))
            {
                //"E" - Взорвать.
                ps->RequestDrive(Commands::DriveAction::Explode, robot);
                return;
            }
            if (isKeyPressed(KA_UNIT_ENTER) || isKeyPressed(KA_UNIT_ENTER_ALT))
            {
                //"Esc", "Пробел","Enter" - Войти и выйти из робота.
                g_IFaceList->LiveRobot();
                return;
            }
        }
        else if (ps->IsTurretMode()) {
            // Space or Enter: out of the turret (TurretControl).
            if (isKeyPressed(KA_UNIT_ENTER) || isKeyPressed(KA_UNIT_ENTER_ALT)) {
                g_IFaceList->LiveRobot();
                return;
            }
        }
        else {
            CMatrixSideUnit *ps = g_MatrixMap->GetPlayerSide();
            if (!FLAG(g_IFaceList->m_IfListFlags, ORDERING_MODE) /*!IS_PREORDERING_NOSELECT*/) {
                //Если мы не в режиме приказа

                if (ps->GetCurGroup() && (ps->m_CurrSel == ROBOT_SELECTED || ps->m_CurrSel == GROUP_SELECTED)) {
                    const bool append = Mods::switches().order_queue && Input::isShiftPressed();
                    const auto prepare = [&](DWORD order, bool queueable = true) {
                        RESETFLAG(g_IFaceList->m_IfListFlags, PREORDER_APPEND);
                        SETFLAG(g_IFaceList->m_IfListFlags, order | ORDERING_MODE);
                        if (append && queueable)
                            SETFLAG(g_IFaceList->m_IfListFlags, PREORDER_APPEND);
                    };
                    if (Mods::switches().formations && vk == KeyBindings::mod_key("formations.Reset")) {
                        Formations::Issue(*ps, Formations::Action::Reset);
                        return;
                    }
                    //Стратегический режим - выбрана группа
                    if (isKeyPressed(KA_UNIT_ENTER) || isKeyPressed(KA_UNIT_ENTER_ALT))
                    {
                        //"Esc", "Пробел","Enter" - Войти и выйти из робота.
                        g_IFaceList->EnterRobot(true);
                    }
                    else if (isKeyPressed(KA_AUTOORDER_ATTACK))
                    {
                        // a"U"to attack - Программа атаки.
                        if (FLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON)) {
                            RESETFLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON | AUTO_CAPTURE_ON | AUTO_PROTECT_ON);
                            ps->IssueGroupOrder(Commands::Type::Stop, D3DXVECTOR3(0, 0, 0), NULL);
                        }
                        else {
                            RESETFLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON | AUTO_CAPTURE_ON | AUTO_PROTECT_ON);
                            SETFLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON);
                            ps->IssueGroupOrder(Commands::Type::AutoAttack, D3DXVECTOR3(0, 0, 0), NULL);
                        }
                    }
                    else if (isKeyPressed(KA_AUTOORDER_CAPTURE))
                    {
                        //"C"apture - Программа захвата.
                        if (FLAG(g_IFaceList->m_IfListFlags, AUTO_CAPTURE_ON)) {
                            RESETFLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON | AUTO_CAPTURE_ON | AUTO_PROTECT_ON);
                            ps->IssueGroupOrder(Commands::Type::Stop, D3DXVECTOR3(0, 0, 0), NULL);
                        }
                        else {
                            RESETFLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON | AUTO_CAPTURE_ON | AUTO_PROTECT_ON);
                            SETFLAG(g_IFaceList->m_IfListFlags, AUTO_CAPTURE_ON);
                            ps->IssueGroupOrder(Commands::Type::AutoCapture, D3DXVECTOR3(0, 0, 0), NULL);
                        }
                    }
                    else if (isKeyPressed(KA_AUTOORDER_DEFEND))
                    {
                        //"D"efender - Программа Охранять Protect
                        if (FLAG(g_IFaceList->m_IfListFlags, AUTO_PROTECT_ON)) {
                            RESETFLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON | AUTO_CAPTURE_ON | AUTO_PROTECT_ON);
                            ps->IssueGroupOrder(Commands::Type::Stop, D3DXVECTOR3(0, 0, 0), NULL);
                        }
                        else {
                            RESETFLAG(g_IFaceList->m_IfListFlags, AUTO_FROBOT_ON | AUTO_CAPTURE_ON | AUTO_PROTECT_ON);
                            SETFLAG(g_IFaceList->m_IfListFlags, AUTO_PROTECT_ON);
                            ps->IssueGroupOrder(Commands::Type::AutoDefence, D3DXVECTOR3(0, 0, 0), NULL);
                        }
                    }
                    else if (isKeyPressed(KA_ORDER_MOVE))
                    {
                        //"M"ove - Двигаться
                        prepare(PREORDER_MOVE);
                    }
                    else if (isKeyPressed(KA_ORDER_STOP))
                    {
                        //"S"top - Стоять
                        // Stop and drop the current orders of the selection.
                        ps->IssueGroupOrder(Commands::Type::Stop, D3DXVECTOR3(0, 0, 0), NULL, 1, append);
                    }
                    else if (isKeyPressed(KA_ORDER_CAPTURE))
                    {
                        // Ta"K"e - Захватить
                        prepare(PREORDER_CAPTURE);
                    }
                    else if (isKeyPressed(KA_ORDER_PATROL))
                    {
                        //"P"atrol - Патрулировать
                        prepare(PREORDER_PATROL, false);
                    }
                    else if (ps->GetCurGroup()->GetBombersCnt() && isKeyPressed(KA_ORDER_EXPLODE))
                    {
                        //"E"xplode - Взорвать
                        prepare(PREORDER_BOMB);
                    }
                    else if (ps->GetCurGroup()->GetRepairsCnt() && isKeyPressed(KA_ORDER_REPAIR))
                    {
                        //"R"epair - Чинить
                        prepare(PREORDER_REPAIR);
                    }
                    else if (isKeyPressed(KA_ORDER_ATTACK))
                    {
                        //"A"ttack
                        prepare(PREORDER_FIRE);
                    }
                }
                else if (ps->m_CurrSel == TURRET_SELECTED && ps->m_ActiveObject && ps->m_ActiveObject->IsCannon()) {
                    // A turret selected (TurretControl): Space or Enter goes in, A orders a target, S cancels the
                    // order, Delete dismantles it.
                    if (isKeyPressed(KA_UNIT_ENTER) || isKeyPressed(KA_UNIT_ENTER_ALT)) {
                        g_IFaceList->EnterRobot(false);
                    }
                    else if (isKeyPressed(KA_ORDER_ATTACK)) {
                        SETFLAG(g_IFaceList->m_IfListFlags, PREORDER_FIRE);
                        SETFLAG(g_IFaceList->m_IfListFlags, ORDERING_MODE);
                    }
                    else if (isKeyPressed(KA_ORDER_STOP)) {
                        ps->IssueTurretOrder(Commands::Type::TurretAttack, NULL);
                    }
                    else if (vk == VK_DELETE) {
                        ps->IssueTurretOrder(Commands::Type::TurretDismantle, NULL);
                    }
                }
                else if (ps->m_CurrSel == BUILDING_SELECTED || ps->m_CurrSel == BASE_SELECTED) {
                    //Стратегический режим - выбрана База\Завод
                    CMatrixBuilding *bld = (CMatrixBuilding *)ps->m_ActiveObject;

                    if (Mods::switches().constructor_keys && ModHooks::hooks().constructor_key && bld->IsBase() &&
                        ps->m_ConstructPanel->IsActive() && ModHooks::hooks().constructor_key(*ps, vk))
                    {
                        // ConstructorKeys (the interface fixes mod): the panel's buttons.
                    }
                    else if (bld->IsBase() && !ps->m_ConstructPanel->IsActive() &&
                        isKeyPressed(KA_BUILD_ROBOT))
                    {
                        //"B"ase - Вход в постройку робота
                        g_IFaceList->m_RCountControl->Reset();
                        g_IFaceList->m_RCountControl->CheckUp();
                        ps->m_ConstructPanel->ActivateAndSelect();
                    }
                    else if (isKeyPressed(KA_BUILD_TURRET))
                    {
                        //"T"urrel - Переход в меню выбора турелей
                        CPoint pl[MAX_PLACES];
                        bool cant_build_tu = false;

                        if ((ps->IsEnoughResources(g_Config.m_CannonsProps[0].m_Resources) ||
                             ps->IsEnoughResources(g_Config.m_CannonsProps[1].m_Resources) ||
                             ps->IsEnoughResources(g_Config.m_CannonsProps[2].m_Resources) ||
                             ps->IsEnoughResources(g_Config.m_CannonsProps[3].m_Resources)) &&
                            (bld->GetPlacesForTurrets(pl) > 0) && (!bld->m_BS.IsMaxItems())) {
                            ps->m_ConstructPanel->ResetGroupNClose();
                            SETFLAG(g_IFaceList->m_IfListFlags, ORDERING_MODE);
                            SETFLAG(g_IFaceList->m_IfListFlags, PREORDER_BUILD_TURRET);

                            CMatrixMapStatic *ms = CMatrixMapStatic::GetFirstLogic();
                            for (; ms; ms = ms->GetNextLogic()) {
                                if (ms == ps->m_ActiveObject && ms->IsLiveBuilding() &&
                                    ms->AsBuilding()->m_Side == PLAYER_SIDE) {
                                    ms->AsBuilding()->CreatePlacesShow();
                                    break;
                                }
                            }
                        }
                    }
                    else if (isKeyPressed(KA_BUILD_HELP)) {
                        //"Н"elp - Вызов подкрепления
                        Commands::Command command;
                        command.side = ps->m_Id;
                        command.type = Commands::Type::Maintenance;
                        command.target = bld->GetSimId();
                        Commands::issue(command);
                    }
                    else if (vk >= VK_0 && vk <= VK_9 && ps->m_ConstructPanel->IsActive() &&
                             ps->m_ConstructPanel->m_FocusedElement) {
                        int key = vk - VK_0;

                        ERobotUnitType type = MRT_EMPTY;
                        ERobotUnitKind kind = RUK_UNKNOWN;
                        int pilon = -1;

                        // RUK_WEAPON_MACHINEGUN      = 1,  1
                        // RUK_WEAPON_CANNON          = 2,  2
                        // RUK_WEAPON_MISSILE         = 3,  3
                        // RUK_WEAPON_FLAMETHROWER    = 4,  4
                        // RUK_WEAPON_MORTAR          = 5,
                        // RUK_WEAPON_LASER           = 6,  5
                        // RUK_WEAPON_BOMB            = 7,
                        // RUK_WEAPON_PLASMA          = 8,  6
                        // RUK_WEAPON_ELECTRIC        = 9,  7
                        // RUK_WEAPON_REPAIR          = 10, 8

                        if (ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON1) {
                            pilon = 0;
                            type = MRT_WEAPON;
                        }
                        else if (ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON2) {
                            pilon = 1;
                            type = MRT_WEAPON;
                        }
                        else if (ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON3) {
                            pilon = 2;
                            type = MRT_WEAPON;
                        }
                        else if (ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON4) {
                            pilon = 3;
                            type = MRT_WEAPON;
                        }
                        else if (key <= 2 && ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON5) {
                            pilon = 4;
                            type = MRT_WEAPON;

                            kind = ERobotUnitKind(key);

                            if (key == 1) {
                                kind = RUK_WEAPON_MORTAR;
                            }
                            else if (key == 2) {
                                kind = RUK_WEAPON_BOMB;
                            }
                        }
                        else if (key <= 4 && ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON_HEAD) {
                            pilon = 0;
                            type = MRT_HEAD;

                            kind = ERobotUnitKind(key);
                        }
                        else if (key && key <= 6 &&
                                 ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON_HULL) {
                            pilon = 0;
                            type = MRT_ARMOR;

                            if (key == 1)
                                kind = ERobotUnitKind(6);
                            else
                                kind = ERobotUnitKind(key - 1);
                        }
                        else if (key && key <= 5 &&
                                 ps->m_ConstructPanel->m_FocusedElement->m_strName == IF_BASE_PILON_CHASSIS) {
                            pilon = 0;
                            type = MRT_CHASSIS;
                            kind = ERobotUnitKind(key);
                        }

                        if (key <= 8 && type == MRT_WEAPON && pilon < 4) {
                            if (key == 0) {
                                kind = ERobotUnitKind(0);
                            }
                            else if (key == 5) {
                                kind = ERobotUnitKind(key + 1);
                            }
                            else if (key > 5) {
                                kind = ERobotUnitKind(key + 2);
                            }
                            else {
                                kind = ERobotUnitKind(key);
                            }
                        }
                        if (int(type))
                            ps->m_Constructor->SuperDjeans(type, kind, pilon);
                    }
                }
            }
            else {
                //Если мы в режиме приказа или постройки пушки

                if (FLAG(g_IFaceList->m_IfListFlags, ORDERING_MODE) &&
                    FLAG(g_IFaceList->m_IfListFlags, PREORDER_BUILD_TURRET) && ps->m_CurrentAction != BUILDING_TURRET) {
                    // player_side->IsEnoughResources(g_Config.m_CannonsProps[1].m_Resources)
                    //Меню выбора турелей:
                    if (isKeyPressed(KA_TURRET_CANNON))
                    {
                        //"C"annon - Турель
                        g_IFaceList->BeginBuildTurret(1);
                    }
                    else if (isKeyPressed(KA_TURRET_GUN))
                    {
                        //"G"un - Пушка
                        g_IFaceList->BeginBuildTurret(2);
                    }
                    else if (isKeyPressed(KA_TURRET_LASER))
                    {
                        //"L"azer - Лазер
                        g_IFaceList->BeginBuildTurret(3);
                    }
                    else if (isKeyPressed(KA_TURRET_ROCKET))
                    {
                        //"R"ocket - Ракетница
                        g_IFaceList->BeginBuildTurret(4);
                    }
                }

                if (isKeyPressed(KA_ORDER_CANCEL))
                {
                    //Канцел
                    if (ps->m_CurrentAction == BUILDING_TURRET) {
                        ps->m_CannonForBuild.Delete();
                        ps->m_CurrentAction = NOTHING_SPECIAL;
                    }
                    g_IFaceList->ResetOrderingMode();
                }
            }
            //Общее для стратегического режима
            if (isKeyPressed(KA_MINIMAP_ZOOMIN))
            {
                //приблизить карту
                g_MatrixMap->m_Minimap.ButtonZoomIn(NULL);
            }
            else if (isKeyPressed(KA_MINIMAP_ZOOMOUT))
            {
                //отдалить карту
                g_MatrixMap->m_Minimap.ButtonZoomOut(NULL);
            }
            else if (isKeyPressed(KA_ORDER_ROBOT_SWITCH1))
            {
                //","
                CMatrixMapStatic *obj = CMatrixMapStatic::GetFirstLogic();
                if (ps->GetCurGroup() && ps->GetCurGroup()->GetObjectsCnt() == 1 &&
                    ps->GetCurGroup()->m_FirstObject->GetObject()->IsLiveRobot()) {
                    obj = ps->GetCurGroup()->m_FirstObject->GetObject()->GetPrevLogic();
                }
                int cnt = 0;
                while (1) {
                    if (obj) {
                        if (obj->IsLiveRobot() && obj->GetSide() == PLAYER_SIDE && !obj->DrivenByTeammate()) {
                            ps->GetCurSelGroup()->RemoveAll();
                            ps->CreateGroupFromCurrent(obj);
                            ps->Select(ROBOT, obj);
                            g_MatrixMap->m_Camera.SetXYStrategy(
                                    D3DXVECTOR2(obj->GetGeoCenter().x, obj->GetGeoCenter().y));
                            return;
                        }
                        obj = obj->GetPrevLogic();
                    }
                    else {
                        if (cnt > 0) {
                            return;
                        }
                        cnt++;
                        obj = CMatrixMapStatic::GetLastLogic();
                    }
                }
            }
            else if (isKeyPressed(KA_ORDER_ROBOT_SWITCH2))
            {
                //"."
                CMatrixMapStatic *obj = CMatrixMapStatic::GetFirstLogic();
                if (ps->GetCurGroup() && ps->GetCurGroup()->GetObjectsCnt() == 1 &&
                    ps->GetCurGroup()->m_FirstObject->GetObject()->IsLiveRobot()) {
                    obj = ps->GetCurGroup()->m_FirstObject->GetObject()->GetNextLogic();
                }
                int cnt = 0;
                while (1) {
                    if (obj) {
                        if (obj->IsLiveRobot() && obj->GetSide() == PLAYER_SIDE && !obj->DrivenByTeammate()) {
                            ps->GetCurSelGroup()->RemoveAll();
                            ps->CreateGroupFromCurrent(obj);
                            ps->Select(ROBOT, obj);
                            g_MatrixMap->m_Camera.SetXYStrategy(
                                    D3DXVECTOR2(obj->GetGeoCenter().x, obj->GetGeoCenter().y));
                            return;
                        }
                        obj = obj->GetNextLogic();
                    }
                    else {
                        if (cnt > 0) {
                            return;
                        }
                        cnt++;
                        obj = CMatrixMapStatic::GetFirstLogic();
                    }
                }
            }
        }

        // The mods' keys (ModApi::Context::on_key), then the digits' groups.
        const bool taken = ModApi::key_down(vk);
        if (!taken && vk >= VK_0 && vk <= VK_9 && !ps->IsArcadeMode() && !ps->m_ConstructPanel->IsActive()) {
            if (CMultiSelection::m_GameSelection) {
                CMultiSelection::m_GameSelection->End(false);
            }

            if (ps->m_CurrentAction == BUILDING_TURRET) {
                ps->m_CannonForBuild.Delete();
                ps->m_CurrentAction = NOTHING_SPECIAL;
            }

            g_IFaceList->ResetOrderingMode();

            if (Input::isVKeyPressed(VK_CONTROL)) {
                ps->AssignBuildingGroup(vk);
                CMatrixMapStatic *o = CMatrixMapStatic::GetFirstLogic();
                while (o) {
                    if (o->IsRobot() && ((CMatrixRobotAI *)o)->GetCtrlGroup() == vk) {
                        ((CMatrixRobotAI *)o)->SetCtrlGroup(0);
                    }
                    else if (o->GetObjectType() == OBJECT_TYPE_FLYER && ((CMatrixFlyer *)o)->GetCtrlGroup() == vk) {
                        ((CMatrixFlyer *)o)->SetCtrlGroup(0);
                    }
                    o = o->GetNextLogic();
                }

                if (ps->GetCurGroup()) {
                    CMatrixGroupObject *go = ps->GetCurGroup()->m_FirstObject;
                    while (go) {
                        if (go->GetObject()->GetObjectType() == OBJECT_TYPE_ROBOTAI) {
                            ((CMatrixRobotAI *)go->GetObject())->SetCtrlGroup(vk);
                        }
                        else if (go->GetObject()->GetObjectType() == OBJECT_TYPE_FLYER) {
                            ((CMatrixFlyer *)go->GetObject())->SetCtrlGroup(vk);
                        }
                        go = go->m_NextObject;
                    }
                }
            }
            else {
                CMatrixMapStatic *o = CMatrixMapStatic::GetFirstLogic();

                static uint8_t prev_key = 0;
                static uint32_t prev_key_time = 0;

                // BuildingGroups: the kept building or turret; pressed again at once, the camera goes to it.
                if (CMatrixMapStatic *building = ps->BuildingInGroup(vk)) {
                    if (ps->m_ActiveObject == building && prev_key == vk &&
                        (g_MatrixMap->GetTime() - prev_key_time) < DOUBLEPRESS_TIME_DELTA) {
                        g_MatrixMap->m_Camera.SetXYStrategy(
                                D3DXVECTOR2(building->GetGeoCenter().x, building->GetGeoCenter().y + 100.0f));
                        return;
                    }
                    prev_key = vk;
                    prev_key_time = g_MatrixMap->GetTime();
                    ps->Select(building->IsCannon() ? TURRET : BUILDING, building);
                    ps->GroupsUnselectSoft();
                    ps->GetCurSelGroup()->RemoveAll();
                    ps->SetCurGroup(NULL);
                    ps->Reselect();
                    return;
                }

                bool prev_unselected = false;
                if (!ps->GetCurGroup()) {
                    prev_unselected = true;
                }
                else if (ps->GetCurGroup() &&
                         prev_key == vk &&
                         (g_MatrixMap->GetTime() - prev_key_time) < DOUBLEPRESS_TIME_DELTA)
                {
                    CMatrixMapStatic *object = NULL;
                    if (ps->GetCurGroup()->m_FirstObject)
                        object = ps->GetCurGroup()->m_FirstObject->GetObject();

                    if (object && object->GetObjectType() == OBJECT_TYPE_ROBOTAI) {
                        if (((CMatrixRobotAI *)object)->GetCtrlGroup() == vk) {
                            // set camera to group position. out

                            g_MatrixMap->m_Camera.SetXYStrategy(
                                    D3DXVECTOR2(object->GetGeoCenter().x, object->GetGeoCenter().y + 100.0f));
                            return;
                        }
                    }
                    else if (object && object->GetObjectType() == OBJECT_TYPE_FLYER) {
                        if (((CMatrixFlyer *)object)->GetCtrlGroup() == vk) {
                            // set camera to group position. out
                            g_MatrixMap->m_Camera.SetXYStrategy(
                                    D3DXVECTOR2(object->GetGeoCenter().x, object->GetGeoCenter().y + 100.0f));
                            return;
                        }
                    }
                }

                prev_key = vk;
                prev_key_time = g_MatrixMap->GetTime();

                while (o) {
                    if (o->GetSide() == PLAYER_SIDE) {
                        if (o->IsLiveRobot() && o->AsRobot()->GetCtrlGroup() == vk && !o->DrivenByTeammate()) {
                            if (!prev_unselected) {
                                prev_unselected = true;
                                ps->SelectedGroupUnselect();
                                ps->GetCurSelGroup()->RemoveAll();
                            }
                            ps->GetCurSelGroup()->AddObject(o, -4);
                        }
                    }
                    o = o->GetNextLogic();
                }
                ///
                if (ps->GetCurSelGroup()->GetFlyersCnt() > 1 || ps->GetCurSelGroup()->GetRobotsCnt() > 1 ||
                    (ps->GetCurSelGroup()->GetFlyersCnt() + ps->GetCurSelGroup()->GetRobotsCnt()) > 1) {
                    ps->CreateGroupFromCurrent();
                    if (ps->GetCurGroup() && ps->GetCurGroup()->GetRobotsCnt() && ps->GetCurGroup()->GetFlyersCnt()) {
                        ps->GetCurGroup()->SortFlyers();
                    }
                    ps->Select(GROUP, NULL);
                }
                else if (ps->GetCurSelGroup()->GetFlyersCnt() == 1 && !ps->GetCurSelGroup()->GetRobotsCnt()) {
                    ps->CreateGroupFromCurrent();
                    ps->Select(FLYER, NULL);
                }
                else if (ps->GetCurSelGroup()->GetRobotsCnt() == 1 && !ps->GetCurSelGroup()->GetFlyersCnt()) {
                    ps->CreateGroupFromCurrent();
                    ps->Select(ROBOT, NULL);
                }
            }
        }
        // BUTTON UNPRESSED
        if (!down)
        {
#if (defined _DEBUG) && !(defined _RELDEBUG)
            if (vk == VK_SPACE) {
                if (sel) {
                    sel->Kill();
                }
                sel = 0;

                if (point.effect) {
                    ((CMatrixEffectPointLight *)point.effect)->Kill(1000);
                    point.Unconnect();
                }
                if (repair) {
                    g_MatrixMap->SubEffect(DEBUG_CALL_INFO, repair);
                    repair = 0;
                }
            }
#endif
        }

// BUTTON PRESSED
#if (defined _DEBUG) && !(defined _RELDEBUG)

        if (vk == VK_Q) {
            g_MatrixMap->DumpLogic();
            g_MatrixMap->m_DI.T(L"LogicDump", L"LogicDump", 1000);
        }
        else if (/*vk == VK_T*/ 0) {
            SSpecialBot sb;
            ZeroMemory(&sb, sizeof(SSpecialBot));

            sb.m_Armor.m_Unit.m_nKind = RUK_ARMOR_FULLSTACK;
            sb.m_Chassis.m_nKind = RUK_CHASSIS_HOVERCRAFT;
            sb.m_Weapon[0].m_Unit.m_nKind = RUK_WEAPON_MISSILE;
            sb.m_Weapon[1].m_Unit.m_nKind = RUK_WEAPON_MISSILE;
            sb.m_Weapon[2].m_Unit.m_nKind = RUK_WEAPON_LASER;
            sb.m_Weapon[3].m_Unit.m_nKind = RUK_WEAPON_PLASMA;
            //            sb.m_Weapon[4].m_Unit.m_nKind = RUK_WEAPON_PLASMA;
            sb.m_Weapon[4].m_Unit.m_nKind = RUK_WEAPON_MORTAR;
            sb.m_Head.m_nKind = RUK_HEAD_BLOCKER;

            int side_id = PLAYER_SIDE;
            CMatrixSideUnit *side = g_MatrixMap->GetSideById(side_id);

            if (side->GetRobotsCnt() + side->GetRobotsInStack() >= side->GetMaxSideRobots()) {
                return;
            }

            sb.m_Team = 0;
            int minr = side->m_Team[sb.m_Team].m_RobotCnt;
            for (int i = 1; i < side->m_TeamCnt; i++) {
                if (side->m_Team[i].m_RobotCnt < minr) {
                    minr = side->m_Team[i].m_RobotCnt;
                    sb.m_Team = i;
                }
            }

            int cnt = side->GetRobotsCnt();
            CMatrixMapStatic *mps = CMatrixMapStatic::GetFirstLogic();
            while (mps) {
                if (mps->GetSide() == side_id && mps->GetObjectType() == OBJECT_TYPE_BUILDING &&
                    mps->AsBuilding()->IsBase()) {
                    cnt += mps->AsBuilding()->m_BS.GetItemsCnt();
                }
                mps = mps->GetNextLogic();
            }

            if (cnt < side->GetMaxSideRobots()) {
                CMatrixMapStatic *mps = CMatrixMapStatic::GetFirstLogic();
                while (mps) {
                    if (mps->GetSide() == side_id && mps->GetObjectType() == OBJECT_TYPE_BUILDING &&
                        mps->AsBuilding()->IsBase()) {
                        if (mps->AsBuilding()->m_BS.GetItemsCnt() < 6) {
                            side->m_Constructor->SetBase(mps->AsBuilding());
                            side->m_Constructor->BuildSpecialBot(sb);
                            break;
                        }
                    }
                    mps = mps->GetNextLogic();
                }
            }
        }
        else if (/*vk == VK_Y*/ 0) {
            SSpecialBot sb;
            ZeroMemory(&sb, sizeof(SSpecialBot));

            sb.m_Armor.m_Unit.m_nKind = RUK_ARMOR_FULLSTACK;
            sb.m_Chassis.m_nKind = RUK_CHASSIS_HOVERCRAFT;
            sb.m_Weapon[0].m_Unit.m_nKind = RUK_WEAPON_MISSILE;
            sb.m_Weapon[1].m_Unit.m_nKind = RUK_WEAPON_MISSILE;
            sb.m_Weapon[2].m_Unit.m_nKind = RUK_WEAPON_LASER;
            sb.m_Weapon[3].m_Unit.m_nKind = RUK_WEAPON_PLASMA;
            //            sb.m_Weapon[4].m_Unit.m_nKind = RUK_WEAPON_PLASMA;
            sb.m_Weapon[4].m_Unit.m_nKind = RUK_WEAPON_MORTAR;
            sb.m_Head.m_nKind = RUK_HEAD_BLOCKER;

            int side_id = 2 /*PLAYER_SIDE*/;
            CMatrixSideUnit *side = g_MatrixMap->GetSideById(side_id);

            if (side->GetRobotsCnt() + side->GetRobotsInStack() >= side->GetMaxSideRobots()) {
                return;
            }

            sb.m_Team = 0;
            int minr = side->m_Team[sb.m_Team].m_RobotCnt;
            for (int i = 1; i < side->m_TeamCnt; i++) {
                if (side->m_Team[i].m_RobotCnt < minr) {
                    minr = side->m_Team[i].m_RobotCnt;
                    sb.m_Team = i;
                }
            }

            int cnt = side->GetRobotsCnt();
            CMatrixMapStatic *mps = CMatrixMapStatic::GetFirstLogic();
            while (mps) {
                if (mps->GetSide() == side_id && mps->GetObjectType() == OBJECT_TYPE_BUILDING &&
                    mps->AsBuilding()->IsBase()) {
                    cnt += mps->AsBuilding()->m_BS.GetItemsCnt();
                }
                mps = mps->GetNextLogic();
            }

            if (cnt < side->GetMaxSideRobots()) {
                CMatrixMapStatic *mps = CMatrixMapStatic::GetFirstLogic();
                while (mps) {
                    if (mps->GetSide() == side_id && mps->GetObjectType() == OBJECT_TYPE_BUILDING &&
                        mps->AsBuilding()->IsBase()) {
                        if (mps->AsBuilding()->m_BS.GetItemsCnt() < 6) {
                            side->m_Constructor->SetBase(mps->AsBuilding());
                            side->m_Constructor->BuildSpecialBot(sb);
                            break;
                        }
                    }
                    mps = mps->GetNextLogic();
                }
            }
        }

        // if(vk == VK_R) {
        //    CMatrixSideUnit* s = g_MatrixMap->GetPlayerSide();
        //    if(s){
        //        s->AddTitan(1000);
        //        s->AddElectronics(1000);
        //        s->AddEnergy(1000);
        //        s->AddPlasma(1000);
        //    }
        //}
        // if(vk == VK_RBRACKET){
        //    if(g_IFaceList){
        //        g_IFaceList->SlideFocusedInterfaceRight();
        //    }
        //}

        // if(vk == VK_LBRACKET){
        //    if(g_IFaceList){
        //        g_IFaceList->SlideFocusedInterfaceLeft();
        //    }
        //}

        if (vk == VK_F11) {
            D3DResource::Dump(D3DRESTYPE_VB);
            // CCache::Dump();
        }
        if (vk == VK_DELETE) {
            if (path)
                path->Kill();
            path = 0;
        }
        if (vk == VK_E) {
            g_MatrixMap->m_Minimap.AddEvent(g_MatrixMap->m_TraceStopPos.x, g_MatrixMap->m_TraceStopPos.y, 0xFF00FF00,
                                            0xFF000000);
        }
        if (vk == VK_F) {
            g_MatrixMap->ResetMaintenanceTime();
            if (IS_TRACE_STOP_OBJECT(g_MatrixMap->m_TraceStopObj) && g_MatrixMap->m_TraceStopObj->IsBuilding()) {
                g_MatrixMap->m_TraceStopObj->AsBuilding()->Maintenance();
            }
        }
#endif
#if (defined _DEBUG) && !(defined _RELDEBUG)
        if (vk == VK_F3) {
            static bool prev = false;
            static D3DXVECTOR3 prevp;
            D3DXVECTOR3 newp, p1, p2;

            CHelper::DestroyByGroup(9090);
            if (prev) {
                newp = g_MatrixMap->m_TraceStopPos;
                CHelper::Create(10000, 9090)
                        ->Cone(prevp, prevp + D3DXVECTOR3(0, 0, 100), 30, 10, 0xFFFFFFFF, 0xFF00FF00, 10);

                p1 = prevp;
                p2 = newp;
                prevp = newp;
            }
            else {
                prevp = g_MatrixMap->m_TraceStopPos;
                prev = true;
                CHelper::Create(10000, 9090)
                        ->Cone(prevp, prevp + D3DXVECTOR3(0, 0, 100), 30, 10, 0xFFFFFFFF, 0xFF00FF00, 10);
                return;
            }

            D3DXVECTOR3 dir(p2 - p1), side;
            float len = D3DXVec3Length(&dir);
            float dd = len / 3;
            dir *= 1.0f / len;
            auto tmp = D3DXVECTOR3(0, 0, 1);
            D3DXVec3Cross(&side, &dir, &tmp);
            D3DXVec3Normalize(&side, &side);

            D3DXVECTOR3 to[128];
            int curi_t = 0;

            for (int idx = 1; idx < 3; ++idx) {
                D3DXVECTOR3 p = p1 + dir * float(idx * dd) + side * FSRND(len) * 0.2f;
                to[curi_t++] = p;

                CHelper::Create(10000, 9090)->Cone(p, p + D3DXVECTOR3(0, 0, 90), 30, 35, 0xFFFFFFFF, 0xFFFF0000, 10);
            }

            to[curi_t++] = p2;
            CHelper::Create(10000, 9090)->Cone(p2, p2 + D3DXVECTOR3(0, 0, 90), 30, 35, 0xFFFFFFFF, 0xFFFF0000, 10);
        }
        {
            // static int from = 0;
            // static int to = 100000;
            // static D3DXVECTOR3 ptfrom;

            // bool fShift=Input::isVKeyPressed(VK_SHIFT);

            if (vk == VK_F7) {
                // ptfrom = g_MatrixMap->m_Camera.GetFrustumCenter();
                // g_MatrixMap->CalcVisTemp(from, to, ptfrom);
                g_MatrixMap->CalcVis();
            }
            // if (vk == VK_F8)
            //{
            //    if (fShift) --to; else ++to;
            //    if (to < from) to = from;

            //    CDText::T("from", from);
            //    CDText::T("to", to);

            //    g_MatrixMap->CalcVisTemp(from, to, ptfrom);
            //}
            // if (vk == VK_F6)
            //{
            //    if (fShift) --from; else ++from;
            //    if (from > to) from = to;
            //    if (from < 0) from = 0;

            //    CDText::T("from", CStr(from));
            //    CDText::T("to", CStr(to));

            //    g_MatrixMap->CalcVisTemp(from, to, ptfrom);
            //}
        }
        // if (vk == VK_F8)
        //{
        //    D3DXVECTOR3 p;
        //    g_MatrixMap->TraceLand(&p, g_MatrixMap->m_Camera.GetFrustumCenter(), g_MatrixMap->m_MouseDir);
        //    CHelper::Create(10000,888)->Line(g_MatrixMap->m_Camera.GetFrustumCenter(), p);
        //}
        if (vk == VK_F6) {
            const D3DXVECTOR3 &cam = g_MatrixMap->m_Camera.GetFrustumCenter();
            int gx = TruncFloat(cam.x / (GLOBAL_SCALE * MAP_GROUP_SIZE));
            int gy = TruncFloat(cam.y / (GLOBAL_SCALE * MAP_GROUP_SIZE));

            if (gx >= 0 && gx < g_MatrixMap->m_GroupSize.x && gy >= 0 && gy < g_MatrixMap->m_GroupSize.y) {
                SGroupVisibility *gv = g_MatrixMap->m_GroupVis + gx + gy * g_MatrixMap->m_GroupSize.x;

                int level = TruncFloat((cam.z - gv->z_from) / GLOBAL_SCALE);

                if (level >= 0 && level < gv->levels_cnt) {
                    int n = gv->levels[level];

                    CHelper::DestroyByGroup(345);
                    for (int i = 0; i < n; ++i) {
                        PCMatrixMapGroup g = gv->vis[i];

                        D3DXVECTOR3 f((g->GetPos0().x + g->GetPos1().x) * 0.5f,
                                      (g->GetPos0().y + g->GetPos1().y) * 0.5f, 0);
                        f.z = g_MatrixMap->GetZ(f.x, f.y);

                        CHelper::Create(10000, 345)
                                ->Cone(f, f + D3DXVECTOR3(0, 0, 100), 30, 30, 0xFF00FF00, 0xFF0000FF, 20);
                    }
                }
            }
        }

        if (vk == VK_F5 && IS_TRACE_STOP_OBJECT(g_MatrixMap->m_TraceStopObj)) {
            if (g_MatrixMap->m_TraceStopObj->IsRobot()) {
                g_MatrixMap->m_TraceStopObj->AsRobot()->m_PosX = 4110.0f;
                g_MatrixMap->m_TraceStopObj->AsRobot()->m_PosY = 2295.0f;
                g_MatrixMap->m_TraceStopObj->RChange(MR_Matrix);
                g_MatrixMap->m_TraceStopObj->RNeed(MR_Matrix);
                g_MatrixMap->m_TraceStopObj->JoinToGroup();

                CPoint sss(Float2Int(4110.0f / GLOBAL_SCALE_MOVE), Float2Int(2295.0f / GLOBAL_SCALE_MOVE));

                g_MatrixMap->GetPlayerSide()->PGOrderAttack(
                        g_MatrixMap->GetPlayerSide()->RobotToLogicGroup(g_MatrixMap->m_TraceStopObj->AsRobot()), sss,
                        NULL);
            }
        }
        if (vk == VK_K && IS_TRACE_STOP_OBJECT(g_MatrixMap->m_TraceStopObj)) {
            CMatrixMapStatic *f = g_MatrixMap->m_TraceStopObj;
            if (f->GetObjectType() == OBJECT_TYPE_FLYER || f->GetObjectType() == OBJECT_TYPE_ROBOTAI) {
                CMatrixMapStatic::SortBegin();

                if (f->IsFlyer())
                    ((CMatrixFlyer *)f)->SetHitpoint(1);
                f->Damage(WEAPON_FLAMETHROWER, f->GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
            }
            else if (f->GetObjectType() == OBJECT_TYPE_MAPOBJECT) {
                f->Damage(WEAPON_BOMB, f->GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
            }
            else if (f->GetObjectType() == OBJECT_TYPE_BUILDING) {
                bool killed = f->Damage(WEAPON_BIGBOOM, f->GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
                if (!killed)
                    killed = f->Damage(WEAPON_BIGBOOM, f->GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
                if (!killed)
                    killed = f->Damage(WEAPON_BIGBOOM, f->GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
                if (!killed)
                    killed = f->Damage(WEAPON_BIGBOOM, f->GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
                if (!killed)
                    killed = f->Damage(WEAPON_BIGBOOM, f->GetGeoCenter(), D3DXVECTOR3(0, 0, 0), 0, NULL);
            }
        }
        if (vk == VK_SPACE) {
            D3DXVECTOR3 pos = g_MatrixMap->m_TraceStopPos;
            pos.z += 10.0f;

            if (0)
                if (point.effect == NULL) {
                    CMatrixEffect::CreatePointLight(&point, pos + D3DXVECTOR3(0, 0, 0), 150, 0xFF0033FF, false);
                }

            if (0)
                if (!sel) {
                    sel = (CMatrixEffectSelection *)CMatrixEffect::CreateSelection(pos, 20);
                    g_MatrixMap->AddEffect(sel);
                }
            if (0)
                if (!repair) {
                    repair = (CMatrixEffectRepair *)CMatrixEffect::CreateRepair(pos, D3DXVECTOR3(1, 0, 0), 200, NULL);
                    g_MatrixMap->AddEffect(repair);
                }
        }
#endif
    }
}

void CFormMatrixGame::SystemEvent(ESysEvent se) {
    DTRACE();
    if (se == SYSEV_POINTER_LEFT && !NetBattle::test_pointer()) {
        g_MatrixMap->m_Cursor.SetPos(-1, -1);
        g_MatrixMap->MouseCam(false);
        if (CMultiSelection::m_GameSelection) CMultiSelection::m_GameSelection->End(false);
    }
    if (se == SYSEV_DEACTIVATING || se == SYSEV_INPUT_RESET) {
        m_Placing = false;
        Input::onFocusLost();
        g_MatrixMap->m_VKeyDown = 0;
        g_MatrixMap->MouseCam(false);
        g_MatrixMap->m_Console.Keyboard(VK_SHIFT, false);
        if (CMultiSelection::m_GameSelection) CMultiSelection::m_GameSelection->End(false);
        Shooter::release();  // (the Windows cursor free in another window)
    }
    if (se == SYSEV_DEACTIVATING) {
        if (FLAG(g_MatrixMap->m_Flags, MMFLAG_VIDEO_RESOURCES_READY)) {
            g_MatrixMap->ReleasePoolDefaultResources();
        }
    }

    if (se == SYSEV_ACTIVATED) {
        if (Display::enabled()) {
            Display::confine_cursor();
        }
        else if (FLAG(g_Flags, GFLAG_FULLSCREEN)) {
            RECT r;
            GetWindowRect(g_Wnd, &r);
            ClipCursor(&r);
        }
    }
}
