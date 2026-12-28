        const std::uint64_t mainStackBase = loadedState.gpr[1] + 4160ULL;
        if (!g_lv2_runtime->StartProcess(loadedState, mainStackBase, 1024ULL * 1024ULL)) {
            g_lv2_runtime.reset();
            g_ppu_image_loaded = false;
        }
    }
    std::wstring message = L"Resultado: ";
    message += g_ppu_image_loaded ? L"executável carregado" :
        (result.status == spx3::loader::GameLoadStatus::UnsupportedEncryptedSelf
            ? L"SELF comercial criptografado não suportado"
            : L"falha ao carregar executável");
    message += L"\n\n";
    message += Utf8ToWide(result.detail);
    if (!result.content_id.empty()) message += L"\nContent ID: " + Utf8ToWide(result.content_id);
    if (g_ppu_image_loaded) {
        wchar_t entry[32]{};
        swprintf_s(entry, L"%llX", static_cast<unsigned long long>(result.entry));
        message += L"\nEntry point: 0x";
        message += entry;
    }
    MessageBoxW(g_main, message.c_str(), L"SPX3 - carregamento de executável", MB_OK |
        (g_ppu_image_loaded ? MB_ICONINFORMATION : MB_ICONWARNING));
    SetStatus(g_ppu_image_loaded
        ? L"ELF carregado e PPU pronta para execução."
        : L"Executável não inicializado; consulte o motivo apresentado.");
}
void SetMemoryProfile(spx3::memory::MemoryProfile profile) {
    g_memory_profile = profile;
    const UINT value = profile == spx3::memory::MemoryProfile::Economy ? 0U :
        (profile == spx3::memory::MemoryProfile::Balanced ? 1U : 2U);
    WritePrivateProfileStringW(L"Memory", L"Profile", std::to_wstring(value).c_str(), kSettingsFile);
    HMENU bar = GetMenu(g_main);
    HMENU config = bar ? GetSubMenu(bar, 2) : nullptr;
    HMENU memory = config ? GetSubMenu(config, 9) : nullptr;
    if (memory) CheckMenuRadioItem(memory, CMD_MEMORY_ECONOMY, CMD_MEMORY_PERFORMANCE,
        CMD_MEMORY_ECONOMY + value, MF_BYCOMMAND);
    RefreshLibrary();
    SetStatus(profile == spx3::memory::MemoryProfile::Economy ?
        L"Perfil econômico ativo: leitura ISO 4 MiB e até 24 capas." :
        (profile == spx3::memory::MemoryProfile::Balanced ?
            L"Perfil equilibrado ativo: leitura ISO 8 MiB e até 64 capas." :
            L"Perfil desempenho ativo: leitura ISO 16 MiB e até 128 capas."));
}
void SetGraphicsBackend(spx3::graphics::Backend backend) {
    if (!spx3::graphics::IsValidBackend(static_cast<unsigned>(backend))) return;
    g_graphics_backend = backend;
    WritePrivateProfileStringW(L"Graphics", L"Backend", std::to_wstring(static_cast<unsigned>(backend)).c_str(), kSettingsFile);
    HMENU bar = GetMenu(g_main);
    HMENU config = bar ? GetSubMenu(bar, 2) : nullptr;
    HMENU graphics = config ? GetSubMenu(config, 2) : nullptr;
    UINT command = CMD_RENDER_D3D11 + static_cast<UINT>(backend);
    if (graphics) CheckMenuRadioItem(graphics, CMD_RENDER_D3D11, CMD_RENDER_OPENGL46, command, MF_BYCOMMAND);
    std::wstring status = L"Preferência salva: ";
    status += spx3::graphics::BackendName(backend);
    status += L". Backend ainda não implementado; a seleção não altera a renderização.";
    SetStatus(status.c_str());
}

void StartPpuExecution() {
    if (!g_ppu_image_loaded) {
        SetStatus(L"Nenhum executável ELF carregado. SELF comercial ainda não é suportado.");
        return;
    }
    if (g_ppu_running) return;
    if (g_ppu.state().halted) {
        SetStatus(L"PPU parada por instrução de halt; use Reiniciar para voltar ao entry point.");
        return;