// GTA3StatsScroll - GTA III 1.0 PC (gta3.exe classico, .text em 0x401000)
// Controla o scroll da tela de Estatisticas (menu de pausa):
//   roda do mouse, setas do teclado e D-pad (via GInput, que escreve no CPad do jogo).
//
// Como funciona (enderecos conferidos no gta3.exe 1.0):
//   CMenuManager::PrintStats (0x482100) calcula o scroll como
//       (CTimer::m_snTimeInMillisecondsPauseMode(0x5F7614) - menu->0x560) * 0.03 px
//   Em 0x482188 existe "sub edx,[ebp+0x560]" (6 bytes). Trocamos por "call Stub; nop",
//   e o Stub devolve em EDX a posicao manual em "ms equivalentes".
//   A lista e circular no jogo original com periodo D = (20*sy + qtdLinhas) * 19*sy pixels
//   (sy = alturaTela/448). O mod faz a posicao manual dar a volta no mesmo periodo:
//   passou do fim do texto -> volta ao comeco; subiu antes do comeco -> vai para o fim.
//
// Compilar: MSVC x86 (ver main.yml). Saida: GTA3StatsScroll.asi

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#pragma comment(lib, "user32.lib")

static const DWORD ADDR_PATCH = 0x482188;                 // sub edx,[ebp+0x560]
static const BYTE  ORIG_PATCH[6] = { 0x2B, 0x95, 0x60, 0x05, 0x00, 0x00 };
static const DWORD ADDR_CHECK = 0x482177;                 // mov edx,[0x5F7614]
static const BYTE  ORIG_CHECK[6] = { 0x8B, 0x15, 0x14, 0x76, 0x5F, 0x00 };
static const DWORD ADDR_PAD0 = 0x6F0360;                  // CPad::Pads[0]; NewState em +0
static const DWORD PAD_DPAD_UP = 0x10, PAD_DPAD_DOWN = 0x12;
static const DWORD PAD_LSTICK_Y = 0x02;                   // LeftStickY: -128 (cima) .. +127 (baixo)

// ---- configuracao (GTA3StatsScroll.ini) ----
static int cEnabled = 1, cWheel = 1, cKeys = 1, cPad = 1, cStick = 1, cInvertWheel = 0;
static int cStickDead = 30;     // zona morta do analogico esquerdo (0..127)
static int cWheelStep = 1200;   // ms equivalentes por "clique" da roda (1000 = 30 px, mesma escala do scroll automatico)
static int cHoldSpeed = 300;    // velocidade ao segurar seta/D-pad, em % do scroll automatico
static int cKeyUp = VK_UP, cKeyDown = VK_DOWN;
static int cAuto = 1;           // 1 = abre com scroll automatico; ao mexer pelo mod ele para ate reabrir a tela
static int cLog = 0;
static char g_iniPath[MAX_PATH], g_logPath[MAX_PATH];

static void Log(const char* msg)
{
    if (!cLog) return;
    FILE* f = fopen(g_logPath, "a");
    if (f) { fprintf(f, "%s\n", msg); fclose(f); }
}

static int GetInt(const char* key, int def)
{
    char buf[32], d[32];
    sprintf(d, "%d", def);
    GetPrivateProfileStringA("StatsScroll", key, d, buf, sizeof(buf), g_iniPath);
    return (int)strtol(buf, NULL, 0);   // aceita decimal ou 0x26
}

static void ReadConfig(HMODULE self)
{
    GetModuleFileNameA(self, g_iniPath, MAX_PATH);
    strcpy(g_logPath, g_iniPath);
    char* dot = strrchr(g_iniPath, '.');
    if (dot) strcpy(dot, ".ini");
    dot = strrchr(g_logPath, '.');
    if (dot) strcpy(dot, ".log");

    cEnabled = GetInt("Enabled", 1);
    cWheel = GetInt("MouseWheel", 1);
    cInvertWheel = GetInt("InvertWheel", 0);
    cKeys = GetInt("Keyboard", 1);
    cPad = GetInt("DPad", 1);
    cStick = GetInt("LeftStick", 1);
    cStickDead = GetInt("StickDeadzone", 30);
    cWheelStep = GetInt("WheelStep", 1200);
    cHoldSpeed = GetInt("HoldSpeed", 300);
    cKeyUp = GetInt("KeyUp", VK_UP);
    cKeyDown = GetInt("KeyDown", VK_DOWN);
    cAuto = GetInt("AutoScroll", 1);
    cLog = GetInt("Log", 0);
}

// ---- roda do mouse: subclass da janela do jogo ----
static volatile LONG g_wheel = 0;
static WNDPROC g_oldProc = NULL;

LRESULT CALLBACK StatsWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_MOUSEWHEEL)
        InterlockedExchangeAdd((LONG*)&g_wheel, (LONG)(short)HIWORD(w));
    return CallWindowProcA(g_oldProc, h, m, w, l);
}

static bool IsGameForeground(HWND* out)
{
    HWND h = GetForegroundWindow();
    if (!h) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return false;
    if (out) *out = h;
    return true;
}

static void EnsureWheelHook()
{
    if (g_oldProc || !cWheel) return;
    HWND h = NULL;
    if (!IsGameForeground(&h)) return;
    g_oldProc = (WNDPROC)SetWindowLongA(h, GWL_WNDPROC, (LONG)(LONG_PTR)StatsWndProc);
    if (g_oldProc) Log("hook da roda instalado");
}

// ---- estado do scroll ----
static LONG  g_pos = 0;               // em ms equivalentes (0 = como ao abrir a pagina)
static DWORD g_stamp = 0, g_lastCall = 0;
static bool  g_first = true, g_manual = false;
static DWORD g_ret = 0;

// periodo da lista circular do jogo, em ms equivalentes (1 ms = 0.03*sy px)
static LONG StatsPeriodMs(int count)
{
    int H = *(volatile int*)0x8F4370;                       // altura da tela
    double sy = (H == 448) ? 1.0 : (double)H * (double)*(volatile float*)0x5F3EFC;
    double D = (20.0 * sy + (double)count) * (19.0 * sy);   // px
    double ms = D / (0.03 * sy);
    if (ms < 1000.0) ms = 1000.0;
    return (LONG)ms;
}

// chamado pelo Stub a cada frame em que a tela de Estatisticas e desenhada
extern "C" DWORD __stdcall StatsScrollUpdate(DWORD stamp, int count)
{
    DWORD now = GetTickCount();
    DWORD dt = now - g_lastCall;

    // pagina recem-aberta (o jogo regrava menu+0x560) ou ficamos um tempo sem desenhar:
    // volta ao inicio e o scroll automatico e rearmado
    if (g_first || stamp != g_stamp || dt > 2000)
    {
        g_first = false;
        g_stamp = stamp;
        g_pos = 0;
        g_manual = false;
        InterlockedExchange((LONG*)&g_wheel, 0);
        dt = 0;
    }
    g_lastCall = now;
    if (dt > 100) dt = 100;

    EnsureWheelHook();
    bool fg = IsGameForeground(NULL);

    LONG delta = 0;
    bool input = false;

    if (cWheel)
    {
        LONG w = InterlockedExchange((LONG*)&g_wheel, 0);
        if (w && fg)
        {
            LONG d = (w * cWheelStep) / 120;
            delta += cInvertWheel ? d : -d;     // roda para cima = sobe a lista
            input = true;
        }
    }

    if (fg)
    {
        // teclado e D-pad contam como UM unico "segurar" (o jogo pode espelhar as setas no D-pad)
        bool up = false, down = false;
        if (cKeys)
        {
            up = up || (GetAsyncKeyState(cKeyUp) & 0x8000) != 0;
            down = down || (GetAsyncKeyState(cKeyDown) & 0x8000) != 0;
        }
        if (cPad)
        {
            up = up || *(volatile short*)(ADDR_PAD0 + PAD_DPAD_UP) != 0;
            down = down || *(volatile short*)(ADDR_PAD0 + PAD_DPAD_DOWN) != 0;
        }
        if (up != down)
        {
            LONG d = (LONG)(dt * cHoldSpeed / 100);
            delta += up ? -d : d;
            input = true;
        }
        else if (cStick && !up)
        {
            // analogico esquerdo: velocidade proporcional a inclinacao
            int y = *(volatile short*)(ADDR_PAD0 + PAD_LSTICK_Y);
            int mag = y < 0 ? -y : y;
            if (mag > 127) mag = 127;
            if (mag > cStickDead)
            {
                int dead = cStickDead < 126 ? cStickDead : 126;
                LONG d = (LONG)((LONGLONG)dt * cHoldSpeed / 100 * (mag - dead) / (127 - dead));
                delta += (y < 0) ? -d : d;   // para cima = valor negativo
                input = true;
            }
        }
    }

    // mexeu pelo mod: o automatico para ate sair da tela e voltar
    if (input) g_manual = true;
    else if (cAuto && !g_manual) delta += (LONG)dt;

    LONG period = StatsPeriodMs(count);
    LONGLONG pos = (LONGLONG)g_pos + delta;
    pos %= period;
    if (pos < 0) pos += period;
    g_pos = (LONG)pos;
    return (DWORD)g_pos;
}

// substitui "sub edx,[ebp+0x560]" (6 bytes -> call + nop); devolve o "tempo decorrido" em EDX
// (em EDI o jogo mantem a quantidade de linhas de estatisticas)
__declspec(naked) void StatsScrollStub()
{
    __asm
    {
        pushad
        push edi
        mov eax, dword ptr [ebp + 0x560]
        push eax
        call StatsScrollUpdate
        mov g_ret, eax
        popad
        mov edx, g_ret
        ret
    }
}

static bool BytesMatch(DWORD addr, const BYTE* expect, int n)
{
    return memcmp((const void*)addr, expect, n) == 0;
}

BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(hMod);
    ReadConfig(hMod);
    if (!cEnabled) return TRUE;

    if (!BytesMatch(ADDR_PATCH, ORIG_PATCH, 6) || !BytesMatch(ADDR_CHECK, ORIG_CHECK, 6))
    {
        Log("gta3.exe nao e a versao 1.0 esperada; nada foi alterado");
        return TRUE;
    }

    BYTE patch[6];
    patch[0] = 0xE8;
    *(DWORD*)(patch + 1) = (DWORD)(DWORD_PTR)&StatsScrollStub - (ADDR_PATCH + 5);
    patch[5] = 0x90;

    DWORD old;
    if (VirtualProtect((LPVOID)ADDR_PATCH, 6, PAGE_EXECUTE_READWRITE, &old))
    {
        memcpy((void*)ADDR_PATCH, patch, 6);
        VirtualProtect((LPVOID)ADDR_PATCH, 6, old, &old);
        FlushInstructionCache(GetCurrentProcess(), (LPCVOID)ADDR_PATCH, 6);
        Log("patch aplicado em 0x482188");
    }
    return TRUE;
}
