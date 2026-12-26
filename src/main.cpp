// Sinusoïdale — ponto de entrada (SDL2 + OpenGL 2 + Dear ImGui)
#include <SDL.h>
#include <SDL_opengl.h>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include "app.h"
#include "imgui.h"
#include "imgui_impl_opengl2.h"
#include "imgui_impl_sdl2.h"

static void loadFonts(float scale) {
    ImGuiIO& io = ImGui::GetIO();
    const char* candidates[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",            // Debian / Ubuntu
        "/usr/local/share/fonts/dejavu/DejaVuSans.ttf",               // FreeBSD
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/local/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"};
    for (const char* f : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(f, ec) && io.Fonts->AddFontFromFileTTF(f, 15.0f * scale)) return;
    }
    io.Fonts->AddFontDefault();
}

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-v")) { printf("%s %s\n", SN_APP_NAME, SN_APP_VERSION); return 0; }
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("Uso: sinusoidale [--demo] [projeto.sinus | arquivo.wav | arquivo.mid]\n");
            return 0;
        }
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "Erro ao iniciar SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    SDL_Window* win = SDL_CreateWindow(SN_APP_NAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1440, 900,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!win) {
        fprintf(stderr, "Erro ao criar janela: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetWindowMinimumSize(win, 960, 600);
    SDL_GLContext gl = SDL_GL_CreateContext(win);
    if (!gl) {
        fprintf(stderr, "Erro ao criar contexto OpenGL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_MakeCurrent(win, gl);
    SDL_GL_SetSwapInterval(1);
    // pouOS: renderização por software (sem aceleração 3D) → ritmo de quadros mais econômico
    const char* glr = (const char*)glGetString(GL_RENDERER);
    const bool softGL = glr && (strstr(glr, "llvmpipe") || strstr(glr, "softpipe") || strstr(glr, "Software"));

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;   // as teclas pertencem aos atalhos da DAW
    static std::string iniPath = sn::Settings::configDir() + "/layout.ini";
    {
        std::error_code ec;
        std::filesystem::create_directories(sn::Settings::configDir(), ec);
    }
    io.IniFilename = iniPath.c_str();
    loadFonts(1.0f);
    ImGui_ImplSDL2_InitForOpenGL(win, gl);
    ImGui_ImplOpenGL2_Init();

    // pouOS: primeira imagem imediata (a janela não fica vazia, mostrando o papel de parede, durante a inicialização)
    glClearColor(0.08f, 0.09f, 0.11f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    SDL_GL_SwapWindow(win);
    SDL_PumpEvents();

    sn::App app;
    app.init(win);
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--demo")) app.loadDemo();
        else if (!strcmp(argv[i], "--mixer")) app.showMixer();
        else if (!strcmp(argv[i], "--plugins") && i + 1 < argc) app.showPluginsOf(atoi(argv[++i]));
        else if (argv[i][0] != '-') app.openFileFromArgs(argv[i]);
    }

    // pouOS: ritmo de quadros. Antes o laço desenhava sem parar (100 % de CPU quando a sincronia vertical não existe,
    // p.ex. renderização por software), o que deixava o sistema inteiro travado. Agora: até 60 quadros/s com interação
    // ou transporte tocando (30 com renderização por software); parado, espera eventos e redesenha 4 a 8 vezes/s (medidores e relógio continuam vivos).
    Uint32 lastFrame = 0;
    int hotFrames = 30;   // quadros completos após a última interação (animações do ImGui)
    while (!app.wantsQuit()) {
        SDL_Event ev;
        bool any = false;
        if (hotFrames <= 0 && !app.animating()) {
            if (SDL_WaitEventTimeout(&ev, softGL ? 250 : 120)) {
                any = true;
                ImGui_ImplSDL2_ProcessEvent(&ev);
                if (ev.type == SDL_QUIT) app.requestQuit();
                if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE && ev.window.windowID == SDL_GetWindowID(win))
                    app.requestQuit();
                if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_q && (ev.key.keysym.mod & KMOD_CTRL)) app.requestQuit();
                if (ev.type == SDL_DROPFILE) {
                    app.openFileFromArgs(ev.drop.file);
                    SDL_free(ev.drop.file);
                }
            }
        }
        while (SDL_PollEvent(&ev)) {
            any = true;
            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) app.requestQuit();
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE && ev.window.windowID == SDL_GetWindowID(win))
                app.requestQuit();
            if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_q && (ev.key.keysym.mod & KMOD_CTRL)) app.requestQuit();
            if (ev.type == SDL_DROPFILE) {
                app.openFileFromArgs(ev.drop.file);
                SDL_free(ev.drop.file);
            }
        }
        if (any) hotFrames = 30;
        else if (hotFrames > 0) --hotFrames;
        if (SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) { SDL_Delay(30); continue; }
        {   // teto de 60 quadros/s mesmo sem sincronia vertical; janela sem foco: 30 quadros/s
            Uint32 minMs = (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) ? (softGL ? 33 : 16) : (softGL ? 66 : 33);
            Uint32 now = SDL_GetTicks();
            if (lastFrame && now - lastFrame < minMs) SDL_Delay(minMs - (now - lastFrame));
            lastFrame = SDL_GetTicks();
        }
        ImGui_ImplOpenGL2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        app.frame();
        ImGui::Render();
        glViewport(0, 0, (int)io.DisplaySize.x * (int)io.DisplayFramebufferScale.x, (int)io.DisplaySize.y * (int)io.DisplayFramebufferScale.y);
        glClearColor(0.08f, 0.09f, 0.11f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(win);
    }

    ImGui_ImplOpenGL2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DeleteContext(gl);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
